"""Tal'darim office constructs: shared body, six roles, five states (Blender).

Spec: docs/design/themes.md sections 3.1-3.3 and 6.2-6.4.
Hard mirror symmetry, sharp iron blades, copper-bronze edge trim, crimson energy
with cyan_core centres, snap-and-hold motion, and hazard-yellow blackout error state.
"""
import math
from types import SimpleNamespace

from mathutils import Vector

import lib
from lib import PX, TAU, circle, rounded

FACING = 25             # degrees about Z, towards the camera
HEAD = (0, 0, 1.10)
HEAD_BACK = -6          # slight upward tilt so headgear never covers eyes

CLOTH = {
    "designer": "slate_light",
    "tester": "teal",
    "implementer": "slate",
    "reviewer": "ivory_shade",
    "artist": "violet_cloth",
    "lead": "navy",
}

REST = {
    "designer": ((-0.31, -0.29, 0.77), (0.28, -0.27, 0.69)),
    "tester": ((-0.26, -0.28, 0.70), (0.34, -0.29, 0.76)),
    "implementer": ((-0.28, -0.29, 0.71), (0.31, -0.30, 0.78)),
    "reviewer": ((-0.29, -0.29, 0.72), (0.40, -0.28, 0.84)),
    "artist": ((-0.29, -0.28, 0.71), (0.33, -0.29, 0.79)),
    "lead": ((-0.27, -0.30, 0.72), (0.29, -0.30, 0.76)),
}


# --- material & motion helpers --------------------------------------------------

def iron(k, mesh, *a, colour="obsidian", **kw):
    return k.lit(mesh, colour, *a, metallic=0.35, roughness=0.35, specular=0.45, **kw)


def bronze(k, mesh, *a, colour="gold", **kw):
    return k.lit(mesh, colour, *a, metallic=0.25, roughness=0.38, specular=0.40, **kw)


def lerp(a, b, t):
    return tuple(x + (y - x) * t for x, y in zip(a, b))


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


def snap_pulse(p, start, up=0.12, hold=0.10, down=0.22, overshoot=0.10):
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


def strike_curve(p, hit_at, draw=0.14, snap=0.07, hold=0.10, ret=0.14):
    """Returns (-1..+1): draws back to -0.65, snaps forward to +1.10, holds +1.0, returns."""
    u = (p - (hit_at - draw - snap)) % 1.0
    if u < draw:
        t = u / draw
        return -0.65 * (t * t * (3.0 - 2.0 * t))
    if u < draw + snap:
        t = (u - draw) / snap
        return -0.65 + 1.75 * (t * t)
    if u < draw + snap + hold:
        t = (u - draw - snap) / hold
        return 1.10 - 0.10 * t
    if u < draw + snap + hold + ret:
        t = (u - draw - snap - hold) / ret
        return 1.0 * (1.0 - t * t * (3.0 - 2.0 * t))
    return 0.0


# --- poses (pure functions of phase p = i / n) ----------------------------------

def make_pose(role, state, i, n):
    t = i / n
    p = SimpleNamespace(
        role=role, state=state, i=i, n=n, t=t,
        body_z=0.0, head_z=0.0, hand_z=0.0,
        shift=0.0, lean=0.0, yaw=0.0, nod=0.0, roll=0.0,
        eyes="calm", energy=1.0, crack_beat=0.75,
        ring_turn=0.0, ring_r=0.27, ring_drop=False,
        shoulder_flare=0.0, lift=0.0, droop=0.0,
        embers=0.0, strike=0.0,
    )
    left, right = REST[role]

    if state == "idle":
        # Bob +-0.015; chest crack beats twice close together then rests; ring steps 60 deg; blink at p=0.6
        p.body_z = 0.015 * math.sin(TAU * t)
        p.head_z = p.body_z
        p.hand_z = p.body_z
        beat1 = math.exp(-((t - 0.16) / 0.065) ** 2)
        beat2 = math.exp(-((t - 0.30) / 0.065) ** 2)
        p.crack_beat = 0.55 + 0.45 * max(beat1, beat2)
        p.ring_turn = 60.0 * snap_step(t, 0.15, dur=0.18, overshoot=0.10)
        blink_frame = round(0.6 * n) % n
        p.eyes = "blink" if i == blink_frame else "calm"

    elif state == "work":
        # Lean 8 deg; snap-strike-hold; ring stops during strikes
        p.lean = 8.0
        p.body_z = 0.010 * math.sin(TAU * 2.0 * t)
        p.head_z = p.body_z
        p.hand_z = p.body_z
        p.eyes = "narrow"
        p.crack_beat = 0.85 + 0.15 * math.sin(TAU * 2.0 * t)
        # Ring steps during calm intervals, holds still during strikes
        p.ring_turn = 30.0 * snap_step(t, 0.02, 0.12, 0.08) + 30.0 * snap_step(t, 0.50, 0.12, 0.08)
        left, right, p.strike = work_hands(role, t, left, right)

    elif state == "talk":
        # Chin lifts, one arm cuts outwards in 2 frames and holds; second smaller cut other side;
        # shoulder blades flare 8 deg with each
        cut1 = snap_pulse(t, 0.08, up=0.14, hold=0.22, down=0.14, overshoot=0.10)
        cut2 = snap_pulse(t, 0.56, up=0.14, hold=0.18, down=0.14, overshoot=0.10)
        p.nod = -8.0 - 4.0 * max(cut1, cut2)
        p.yaw = 7.0 * cut1 - 5.0 * cut2
        p.body_z = 0.012 * math.sin(TAU * t)
        p.head_z = p.body_z
        p.hand_z = p.body_z
        p.shoulder_flare = 8.0 * max(cut1, cut2)
        p.ring_turn = 30.0 * snap_step(t, 0.08, 0.15, 0.10) + 30.0 * snap_step(t, 0.56, 0.15, 0.10)
        p.eyes = "tall"
        p.crack_beat = 0.75 + 0.25 * max(cut1, cut2)
        # Free hand cuts out and up to z ~ 0.95
        lx_gain = 0.05 if role == "artist" else 0.14
        left = (left[0] - lx_gain * cut1, left[1] - 0.04 * cut1, min(0.96, left[2] + 0.22 * cut1))
        rx_gain = 0.04 if role == "artist" else 0.09
        right = (right[0] + rx_gain * cut2, right[1] - 0.02 * cut2, min(0.95, right[2] + 0.14 * cut2))

    elif state == "done":
        # Crouch 0.04 (0..0.1), snap up 0.12 (0.1..0.2), arms straight up, blades fan out,
        # ring bursts to r=0.36 and closes; hard stop at p=0.7, embers fade by 0.85
        if t < 0.10:
            u = t / 0.10
            rise = -0.04 * u
            up_u = 0.0
            burst = 0.0
        elif t < 0.24:
            u = (t - 0.10) / 0.14
            rise = -0.04 + 0.16 * (1.10 * u if u < 0.8 else (1.10 - 0.10 * (u - 0.8) / 0.2))
            up_u = min(1.08, u * 1.15)
            burst = math.sin(math.pi * min(1.0, u))
        elif t < 0.70:
            u = (t - 0.24) / 0.46
            # Settle crisply to rest by p=0.70
            s = u * u * (3.0 - 2.0 * u)
            rise = 0.12 * (1.0 - s)
            up_u = 1.0 - s
            burst = max(0.0, 1.0 - u * 2.2)
        else:
            rise = 0.0
            up_u = 0.0
            burst = 0.0
        p.body_z = p.head_z = p.hand_z = rise
        p.lift = 0.14 * up_u
        p.shoulder_flare = 18.0 * up_u
        p.ring_r = 0.27 + 0.09 * burst
        p.ring_turn = 60.0 * min(1.0, t / 0.55)
        p.nod = -6.0 * up_u
        p.eyes = "happy" if t >= 0.16 else "tall"
        p.crack_beat = 1.0 if t < 0.55 else 0.75
        p.embers = max(0.0, 1.0 - (t - 0.15) / 0.70) if t >= 0.15 else 0.0
        hi_l = (-0.38, -0.18, 1.18)
        hi_r = (0.38, -0.18, 1.14 if role != "reviewer" else 1.04)
        left, right = lerp(left, hi_l, min(1.0, up_u)), lerp(right, hi_r, min(1.0, up_u))

    elif state == "error":
        # Body 0.06 lower, head 15 deg down to one side; crack, ring & prop go DARK;
        # two ring segments hang 0.08 lower; jolt of 0.015 twice per loop; shoulder blades fold down
        jolt1 = math.exp(-((t - 0.22) / 0.055) ** 2)
        jolt2 = math.exp(-((t - 0.72) / 0.055) ** 2)
        jolt = jolt1 - jolt2
        p.shift = 0.015 * jolt
        p.body_z = -0.06 + 0.005 * math.sin(TAU * t)
        p.head_z = p.body_z - 0.015
        p.hand_z = 0.004 * math.sin(TAU * t + 0.5)
        p.lean = 7.0
        p.nod = 12.0
        p.roll = -15.0 + 3.0 * jolt
        p.eyes = "error"
        p.energy = 0.0          # RED GOES OUT!
        p.crack_beat = 0.0
        p.ring_drop = True
        p.shoulder_flare = -28.0
        p.droop = 18.0
        left = (left[0] * 0.90, -0.33, 0.64)
        right = (right[0] * 0.92, -0.33, 0.645 if role != "reviewer" else 0.72)

    p.hands = {-1: left, 1: right}
    return p


def work_hands(role, t, left, right):
    st = 0.0
    if role == "designer":
        # Dividers stab twice (p=0.22, p=0.62)
        s1 = strike_curve(t, 0.22, draw=0.10, snap=0.06, hold=0.08, ret=0.10)
        s2 = strike_curve(t, 0.62, draw=0.10, snap=0.06, hold=0.08, ret=0.10)
        st = max(s1, s2, key=abs)
        left = (left[0] + 0.14 * st, left[1] - 0.05 * max(0.0, st), left[2] + 0.08 * (s1 - s2))
    elif role == "tester":
        # Three-pronged probe strikes forward (p=0.30, 0.75)
        s1 = strike_curve(t, 0.30, draw=0.12, snap=0.06, hold=0.10, ret=0.12)
        s2 = strike_curve(t, 0.75, draw=0.12, snap=0.06, hold=0.10, ret=0.12)
        st = max(s1, s2, key=abs)
        right = (right[0] + 0.04 * st, right[1] - 0.08 * max(0.0, st), right[2] + 0.09 * st)
        left = (left[0], left[1], left[2] + 0.02 * math.sin(TAU * 2.0 * t))
    elif role == "implementer":
        # Two crisp hammer blows (p=0.25, p=0.75)
        s1 = strike_curve(t, 0.25, draw=0.14, snap=0.06, hold=0.08, ret=0.12)
        s2 = strike_curve(t, 0.75, draw=0.14, snap=0.06, hold=0.08, ret=0.12)
        st = max(s1, s2, key=abs)
        # Draw back raises hand high; snap brings hammer down hard
        right = (right[0] + 0.03 * max(0.0, st), right[1] - 0.05 * max(0.0, st),
                 0.82 - 0.16 * st)
        left = (-0.26, -0.32, 0.69)
    elif role == "reviewer":
        # Triangle snaps in front of face (p=0.18..0.58), holds, snaps back
        snap_in = snap_pulse(t, 0.15, up=0.10, hold=0.34, down=0.10, overshoot=0.08)
        st = snap_in
        x = 0.40 - 0.31 * min(1.05, snap_in)
        right = (x, -0.40, 0.83 + 0.02 * snap_in)
    elif role == "artist":
        # Three straight slashes (p=0.18, 0.44, 0.70) making a triangle
        if t < 0.32:
            u = snap_step(t, 0.10, 0.14, 0.08)
            right = lerp((0.24, -0.32, 0.72), (0.37, -0.32, 0.90), min(1.0, u))
            st = u
        elif t < 0.58:
            u = snap_step(t, 0.36, 0.14, 0.08)
            right = lerp((0.37, -0.32, 0.90), (0.40, -0.32, 0.72), min(1.0, u))
            st = u
        elif t < 0.84:
            u = snap_step(t, 0.62, 0.14, 0.08)
            right = lerp((0.40, -0.32, 0.72), (0.24, -0.32, 0.72), min(1.0, u))
            st = u
        else:
            u = (t - 0.84) / 0.16
            right = lerp((0.24, -0.32, 0.72), (0.24, -0.32, 0.72), u)
            st = 0.0
    elif role == "lead":
        # Sceptre strikes down at p=0.20, holds, lifts back
        st = strike_curve(t, 0.20, draw=0.12, snap=0.06, hold=0.22, ret=0.18)
        right = (right[0], right[1] - 0.04 * max(0.0, st), right[2] - 0.10 * st)
        left = (left[0] - 0.04 * max(0.0, st), left[1], left[2] + 0.04 * max(0.0, st))
    return left, right, st


# --- shared body (section 6.2) --------------------------------------------------

def body(k, p):
    role = p.role
    cloth = CLOTH[role]
    lit = p.energy > 0.05

    # Lower body: three iron blades meeting at tip z=0.52 (r=0.20) to z=0.10, with cyan gap between
    for idx in range(3):
        ang = idx * 120.0 + 30.0
        with k.at(rot=(0, 0, ang)):
            blade = ((0.18, 0, 0.52, 0.052, 0.032),
                     (0.13, 0, 0.34, 0.046, 0.028),
                     (0.03, 0, 0.10, 0.004, 0.004))
            iron(k, lib.sweep(blade, 10, up=(1, 0, 0), shape="blade"), colour="obsidian", name="tail_blade")
            bronze(k, lib.sweep(((0.20, 0, 0.50, 0.009, 0.008),
                                 (0.04, 0, 0.14, 0.003, 0.003)),
                                6, up=(1, 0, 0), shape="blade"), name="tail_trim")
    if lit:
        k.crystal(lib.gem(((0, 0.12, 0), (0.065, 0.32, 0), (0.09, 0.48, 1)), 6), "cyan",
                  bright=0.85, name="tail_core")
        k.glow(lib.gem(((0, 0.16, 0), (0.035, 0.36, 0), (0, 0.47, 0)), 4), "cyan_core",
               name="tail_core_hot")
    else:
        iron(k, lib.gem(((0, 0.14, 0), (0.06, 0.34, 0), (0.08, 0.48, 0)), 6),
             colour="void", name="tail_core_dead")

    # Ritual ring of six segments at z=0.36, r=p.ring_r (0.27 normal, 0.36 done burst), tilted 0 deg
    with k.at((0, 0, 0.36), (0, 0, p.ring_turn)):
        for seg in range(6):
            a0 = seg * 60.0 + 9.0
            a1 = (seg + 1) * 60.0 - 9.0
            dz = -0.08 if (p.ring_drop and seg in (1, 4)) else 0.0
            tilt = (14, -10, 0) if (p.ring_drop and seg in (1, 4)) else (0, 0, 0)
            with k.at((0, 0, dz), tilt):
                iron(k, lib.arc_band(p.ring_r - 0.025, p.ring_r + 0.022, a0, a1, height=0.028, n=5),
                     (0, 0, -0.014), colour="obsidian", name="ritual_ring")
                if lit:
                    k.glow(lib.arc_band(p.ring_r - 0.030, p.ring_r - 0.014, a0 + 2, a1 - 2,
                                        height=0.014, n=4),
                           "cyan", (0, 0, -0.007), name="ritual_ring_glow")
                    k.glow(lib.arc_band(p.ring_r - 0.026, p.ring_r - 0.018, a0 + 6, a1 - 6,
                                        height=0.008, n=3),
                           "cyan_core", (0, 0, -0.004), name="ritual_ring_core")

    # Torso: inverted wedge, 6-sided, z 0.47 (r=0.13) to 0.88 (r=0.23)
    torso_prof = ((0, 0.46), (0.13, 0.47), (0.175, 0.62), (0.215, 0.78),
                  (0.230, 0.86), (0.18, 0.89), (0, 0.89))
    iron(k, lib.lathe(torso_prof, 6, None), colour="obsidian", name="torso")
    bronze(k, lib.arc_band(0.165, 0.195, 0, 360, height=0.022, n=6), (0, 0, 0.865), name="collar")

    # Role cloth tabard (z 0.50 to 0.80) + back plate
    tabard = ((0.0, 0.48), (0.105, 0.56), (0.125, 0.80), (-0.125, 0.80), (-0.105, 0.56))
    k.lit(lib.prism(tabard, -0.015, 0.015, 0.004, 1), cloth, (0, -0.185, 0), (90, 0, 0),
          metallic=0.05, roughness=0.65, name="tabard")
    k.lit(lib.prism(tabard, -0.015, 0.015, 0.004, 1), cloth, (0, 0.175, 0), (90, 0, 0),
          metallic=0.05, roughness=0.65, name="back_plate")
    # Thin bronze edge on tabard
    bronze(k, lib.stroke(tabard + (tabard[0],), 0.012), (0, -0.202, 0), (90, 0, 0), name="tabard_trim")

    # V-shaped crack on the chest (3 px wide), glowing crimson + cyan_core (DARK in error!)
    v_pts = ((-0.105, 0.81), (0.0, 0.62), (0.105, 0.81))
    if lit:
        k.glow(lib.stroke(v_pts, 0.030), "cyan", (0, -0.206, 0), (90, 0, 0),
               bright=p.crack_beat, name="chest_crack")
        k.glow(lib.stroke(v_pts, 0.013), "cyan_core", (0, -0.210, 0), (90, 0, 0),
               bright=p.crack_beat, name="chest_crack_core")
    else:
        iron(k, lib.stroke(v_pts, 0.024), (0, -0.206, 0), (90, 0, 0), colour="void", name="chest_crack_dead")

    # Shoulders at x +-0.29, z 0.86: two blades each (0.24 and 0.15 long), pointing out and up 35 deg
    # Lead has shoulder blades 1.5x longer!
    b_scale = 1.5 if role == "lead" else 1.0
    for s in (-1, 1):
        with k.at((s * 0.28, 0, 0.855), (0, -s * p.shoulder_flare, 0)):
            # Outer/upper main blade (0.24 * b_scale)
            L1 = 0.24 * b_scale
            dx1, dz1 = s * L1 * math.cos(math.radians(35)), L1 * math.sin(math.radians(35))
            b1 = ((0.0, 0, 0.0, 0.048, 0.026),
                  (dx1 * 0.45, -0.01, dz1 * 0.45, 0.056, 0.028),
                  (dx1, -0.02, dz1, 0.003, 0.003))
            iron(k, lib.sweep(b1, 10, up=(0, 1, 0), shape="blade"), colour="obsidian", name="shoulder_blade_hi")
            bronze(k, lib.sweep(((0.0, -0.018, 0.015, 0.010, 0.008),
                                 (dx1 * 0.88, -0.025, dz1 * 0.88, 0.004, 0.004)),
                                6, up=(0, 1, 0), shape="blade"), name="shoulder_trim")
            # Secondary lower/forward blade (0.15 * b_scale)
            L2 = 0.15 * b_scale
            dx2, dz2 = s * L2 * math.cos(math.radians(22)), L2 * math.sin(math.radians(22))
            b2 = ((0.0, -0.045, -0.03, 0.036, 0.020),
                  (dx2 * 0.5, -0.055, -0.03 + dz2 * 0.5, 0.040, 0.022),
                  (dx2, -0.065, -0.03 + dz2, 0.003, 0.003))
            iron(k, lib.sweep(b2, 8, up=(0, 1, 0), shape="blade"), colour="navy", name="shoulder_blade_lo")
            if lit:
                k.glow(lib.flat(((0, -0.018), (0.014, 0), (0, 0.018), (-0.014, 0))),
                       "cyan_core", (s * 0.05, -0.055, 0.01), (90, 0, 0), name="shoulder_pip")

    # Lead's short iron mantle
    if role == "lead":
        mantle = ((0.20, 0.90), (0.28, 0.84), (0.35, 0.70), (0.38, 0.54), (0.36, 0.52))
        iron(k, lib.lathe(mantle, 10, None, (40, 260)), colour="navy", name="iron_mantle")
        bronze(k, lib.arc_band(0.35, 0.385, 45, 255, height=0.018, n=10), (0, 0, 0.53), name="mantle_trim")


def eye(k, p, s, where=None, size=1.0):
    """Slanted eye (12 deg inwards) at x +-0.08, z 1.10; >= 6 px high with halo."""
    x, z = s * 0.080, 0.006
    loc = where or (x, -0.192, z)
    colour, halo, bright = "cyan_core", "cyan", 1.0
    w, h, tilt = 0.040, 0.048, s * 12.0
    if p.eyes == "blink":
        w, h = 0.042, 0.009
    elif p.eyes == "narrow":
        w, h = 0.042, 0.034
    elif p.eyes == "tall":
        w, h = 0.042, 0.058
    elif p.eyes == "error":
        w, h, tilt = 0.048, 0.028, s * 24.0
        colour = halo = "error"
        if s > 0:
            # Right eye flickers sharply in error state
            bright = 0.30 if (p.i % 3 == 1) else 1.0
    turn = 0 if where else s * 18.0
    if p.eyes == "happy":
        arc = tuple((q * 0.046, 0, 0.024 - 0.048 * q * q, 0.015, 0.015)
                    for q in (-1, -0.5, 0.0, 0.5, 1))
        k.glow(lib.sweep(arc, 10, 6, up=(0, 1, 0)), colour, (loc[0], loc[1] - 0.004, loc[2]),
               (0, 0, turn), size, name="eye")
    else:
        # Sharp diamond/slanted eye
        shape = ((0, h * size), (w * size, 0), (0, -h * size), (-w * size, 0))
        k.glow(lib.flat(shape), colour, loc, (90, tilt, turn), name="eye", bright=bright)
    k.halo((loc[0], loc[1] + 0.005, loc[2]), circle(0.036 * size, 12, max(h, 0.025) * 0.9 * size),
           4.5, halo, 0.34 * bright, name="eye_halo")


def behind_lens(p):
    """Side of the eye enlarged by the reviewer's triangular lens, or 0."""
    if p.role != "reviewer" or p.state != "work":
        return 0
    return 1 if p.strike > 0.65 else 0


def head(k, p):
    # Faceted iron helm: half-size 0.20 x 0.20 x 0.22
    helm = lib.gem(((0, -0.18, 0), (0.16, -0.12, 0), (0.21, 0.0, 0),
                    (0.19, 0.14, 0), (0.12, 0.21, 0), (0, 0.23, 0)), 6)
    iron(k, helm, (0, 0.01, 0), (0, 0, 30), colour="obsidian", name="helm")

    # Ivory angular faceplate with pointed chin down to z=0.88 (local -0.22)
    face = ((0.0, -0.22), (0.155, -0.08), (0.175, 0.11), (0.0, 0.17), (-0.175, 0.11), (-0.155, -0.08))
    k.lit(lib.prism(face, -0.045, 0.022, 0.005, 1), "ivory", (0, -0.158, 0), (90, 0, 0),
          metallic=0.05, roughness=0.42, name="faceplate")
    # Thin bronze jaw/brow trim
    bronze(k, lib.stroke(((-0.15, -0.08), (0.0, -0.22), (0.15, -0.08)), 0.014),
           (0, -0.184, 0), (90, 0, 0), name="chin_trim")

    # Dark V-shaped visor (obsidian)
    visor = ((-0.165, 0.075), (0.0, 0.015), (0.165, 0.075),
             (0.145, -0.035), (0.0, -0.085), (-0.145, -0.035))
    iron(k, lib.prism(visor, -0.015, 0.012, 0.003, 1), (0, -0.182, 0.01), (90, 0, 0),
         colour="void", name="visor")

    for s in (-1, 1):
        if s != behind_lens(p):
            eye(k, p, s)


def hand(k, p, s, scale=1.0, turn=(0, 0, 0)):
    """4-sided iron hand (r=0.075) with 3 claw plates and ivory palm so hands stand out."""
    x, y, z = p.hands[s]
    with k.at((x, y, z), turn, scale):
        # 4-sided iron fist/back
        iron(k, lib.box(0.11, 0.11, 0.10, 0.007, 1), (0, 0.01, 0), (0, 0, 45),
             colour="obsidian", name="hand_iron")
        # Bright ivory palm facing camera/front so hands read cleanly at zoom 1!
        k.lit(lib.box(0.082, 0.040, 0.082, 0.005, 1), "ivory", (-s * 0.01, -0.052, 0.0),
              (0, 0, s * 15), metallic=0.0, roughness=0.45, name="hand_palm")
        # Three sharp claw plates
        for q in (-1, 0, 1):
            claw = ((q * 0.032, -0.03, 0.04, 0.012, 0.008),
                    (q * 0.038, -0.085, -0.01, 0.009, 0.007),
                    (q * 0.032, -0.06, -0.075, 0.002, 0.002))
            bronze(k, lib.sweep(claw, 6, up=(0, 1, 0), shape="blade"), name="claw")


# --- headgear per role (in head space, section 6.3) -----------------------------

def hat_designer(k, p):
    """Flat ring of eight blades, r=0.42, at z=1.36 (local +0.26), like a cut sun wheel, level."""
    lit = p.energy > 0.05
    with k.at((0, 0.01, 0.25)):
        # Inner bronze/iron collar ring
        iron(k, lib.arc_band(0.15, 0.21, 0, 360, height=0.032, n=8), (0, 0, -0.016),
             colour="obsidian", name="wheel_hub")
        bronze(k, lib.arc_band(0.19, 0.22, 0, 360, height=0.018, n=8), (0, 0, 0.008), name="wheel_ring")
        # Eight radiating flat blades out to r=0.42
        for idx in range(8):
            ang = idx * 45.0
            with k.at(rot=(0, 0, ang)):
                blade = ((0.18, 0, 0.0, 0.048, 0.014),
                         (0.32, 0, 0.0, 0.042, 0.012),
                         (0.42, 0, 0.004, 0.003, 0.003))
                iron(k, lib.sweep(blade, 6, up=(0, 0, 1), shape="blade"),
                     colour="obsidian" if idx % 2 == 0 else "navy", name="sun_blade")
                bronze(k, lib.sweep(((0.20, 0, 0.012, 0.008, 0.005),
                                     (0.39, 0, 0.010, 0.003, 0.003)),
                                    4, up=(0, 0, 1), shape="blade"), name="sun_blade_trim")
                if lit and idx % 2 == 0:
                    k.glow(lib.flat(((0.23, -0.010), (0.31, 0), (0.23, 0.010))),
                           "cyan_core", (0, 0, 0.016), name="sun_pip")


def hat_tester(k, p):
    """Two straight prongs in a V, tips at x +-0.30 (right +0.26 for glyph box), z=1.62 (local +0.52),
    with a red arc between them now and then."""
    lit = p.energy > 0.05
    bronze(k, lib.box(0.28, 0.06, 0.045, 0.006, 1), (0, -0.08, 0.19), name="fork_bridge")
    tips = []
    for s in (-1, 1):
        tx = s * (0.26 if s > 0 else 0.30)
        tip = (tx, 0.0, 0.52)
        tips.append(tip)
        prong = ((s * 0.10, -0.04, 0.18, 0.044, 0.032),
                 (s * 0.19, -0.02, 0.36, 0.036, 0.028),
                 (*tip, 0.005, 0.005))
        iron(k, lib.sweep(prong, 8, up=(0, 1, 0), shape="blade"), colour="obsidian", name="fork_prong")
        bronze(k, lib.sweep(((s * 0.10, -0.055, 0.20, 0.012, 0.009),
                             (tx * 0.92, -0.015, 0.48, 0.006, 0.006)),
                            6, up=(0, 1, 0), shape="blade"), name="fork_trim")
        if lit:
            k.glow(lib.gem(((0, -0.025, 0), (0.020, 0, 0), (0, 0.032, 0)), 4),
                   "cyan_core", (tx, 0.0, 0.51), name="fork_tip")
    # Red arc jumping between the prongs now and then (always active during work strike, periodic in idle/talk)
    show_arc = lit and (
        (p.state == "work" and abs(p.strike) > 0.25)
        or (p.state == "idle" and 0.15 <= p.t <= 0.42)
        or (p.state in ("talk", "done"))
    )
    if show_arc:
        l_tip, r_tip = tips[0], tips[1]
        zig = 0.035 * math.sin(TAU * 4.0 * p.t)
        pts = (
            (l_tip[0] * 0.92, -0.01, 0.46),
            (-0.09, -0.02, 0.49 + zig),
            (0.0, -0.02, 0.43 - zig),
            (0.09, -0.02, 0.49 + zig * 0.7),
            (r_tip[0] * 0.92, -0.01, 0.46),
        )
        k.glow(lib.sweep(tuple((*pt, 0.016, 0.016) for pt in pts), 8, 6, up=(0, 1, 0)),
               "cyan", name="fork_arc")
        k.glow(lib.sweep(tuple((*pt, 0.007, 0.007) for pt in pts), 8, 4, up=(0, 1, 0)),
               "cyan_core", (0, -0.006, 0), name="fork_arc_core")


def hat_implementer(k, p):
    """Anvil helm: flat iron top 0.54 x 0.40 at z=1.40 (local +0.30) with bronze edge <= 0.03 wide,
    two side plates down to z=0.95 (-0.15)."""
    lit = p.energy > 0.05
    # Heavy flat iron anvil crown (dark iron top, bronze only on edges <= 0.03 wide)
    iron(k, lib.box(0.54, 0.40, 0.14, 0.007, 1), (0, 0.02, 0.24), colour="obsidian", name="anvil_top")
    rim = ((-0.265, -0.175), (0.265, -0.175), (0.265, 0.215), (-0.265, 0.215), (-0.265, -0.175))
    bronze(k, lib.stroke(rim, 0.024), (0, 0, 0.312), name="anvil_rim")
    # Slanted anvil wings at the sides of the top plate
    for s in (-1, 1):
        wing = ((s * 0.25, 0.02, 0.28, 0.04, 0.18), (s * 0.33, 0.02, 0.30, 0.01, 0.12))
        iron(k, lib.sweep(wing, 4, up=(0, 1, 0), shape="blade"), colour="navy", name="anvil_wing")
        # Heavy side plates down to local -0.15 (world z=0.95)
        iron(k, lib.box(0.075, 0.30, 0.36, 0.006, 1), (s * 0.225, 0.02, 0.03),
             colour="obsidian", name="side_plate")
        bronze(k, lib.box(0.082, 0.31, 0.022, 0.004, 1), (s * 0.225, 0.02, -0.14), name="side_trim")
        if lit:
            k.glow(lib.box(0.012, 0.16, 0.024, 0), "cyan", (s * 0.266, 0.0, 0.04), name="vent")
            k.glow(lib.box(0.008, 0.12, 0.010, 0), "cyan_core", (s * 0.270, 0.0, 0.04), name="vent_core")


def hat_reviewer(k, p):
    """Single tall blade crest, front to back, z=1.32..1.88 (local +0.22..+0.78), 0.06 wide,
    plus two short blades beside it."""
    # Tall central longitudinal fin
    crest = ((0.0, -0.18, 0.18, 0.032, 0.058),
             (0.0, -0.06, 0.45, 0.032, 0.135),
             (0.0, 0.08, 0.63, 0.024, 0.105),
             (0.0, 0.15, 0.72, 0.004, 0.008))
    iron(k, lib.sweep(crest, 12, up=(0, 1, 0), shape="blade"), colour="navy", name="crest_main")
    bronze(k, lib.sweep(((0.0, -0.185, 0.21, 0.015, 0.016),
                         (0.0, -0.055, 0.47, 0.015, 0.016),
                         (0.0, 0.14, 0.70, 0.005, 0.005)),
                        10, up=(0, 1, 0), shape="blade"), colour="gold_light", name="crest_edge")
    # Two short flanking blades
    for s in (-1, 1):
        flank = ((s * 0.13, -0.06, 0.16, 0.022, 0.045),
                 (s * 0.15, 0.04, 0.38, 0.018, 0.055),
                 (s * 0.14, 0.12, 0.46, 0.003, 0.004))
        iron(k, lib.sweep(flank, 8, up=(0, 1, 0), shape="blade"), colour="navy", name="crest_flank")
    if p.energy > 0.05:
        k.glow(lib.flat(((0, -0.03), (0.018, 0), (0, 0.04), (-0.018, 0))),
               "cyan_core", (0, -0.205, 0.20), (90, 0, 0), name="crest_gem")


def hat_artist(k, p):
    """Fan of five swept feather blades, all to the back, z=1.25..1.75 (local +0.15..+0.65),
    spread 0.60, longest in the middle. Keep right side clear of glyph box."""
    # Five blades in a dramatic rear fan (angles skewed slightly left so right edge stays <= 0.27)
    specs = (
        (-0.34, 0.36, -42),
        (-0.18, 0.54, -22),
        (-0.02, 0.66, -4),
        (0.13,  0.52, 16),
        (0.24,  0.34, 34),
    )
    lit = p.energy > 0.05
    for idx, (tx, tz, roll) in enumerate(specs):
        blade = ((tx * 0.22, 0.06, 0.15, 0.036, 0.014),
                 (tx * 0.65, 0.18, 0.15 + (tz - 0.15) * 0.58, 0.052, 0.016),
                 (tx, 0.26, tz, 0.003, 0.003))
        iron(k, lib.sweep(blade, 10, up=(0, 1, 0), shape="blade"),
             colour="obsidian" if idx % 2 == 0 else "navy", name="fan_blade")
        bronze(k, lib.sweep(((tx * 0.25, 0.045, 0.17, 0.009, 0.007),
                             (tx * 0.90, 0.23, tz * 0.94, 0.003, 0.003)),
                            8, up=(0, 1, 0), shape="blade"), name="fan_rib")
        if lit and idx in (1, 2, 3):
            k.glow(lib.sweep(((tx * 0.40, 0.12, 0.28, 0.008, 0.006),
                              (tx * 0.80, 0.22, tz * 0.84, 0.005, 0.004)),
                             6, up=(0, 1, 0), shape="blade"),
                   "violet_light" if idx != 2 else "cyan", name="fan_vein")


def hat_lead(k, p):
    """Crown of five spikes, middle to z=1.90 (local +0.80), outer ones at x +-0.30, z=1.48 (+0.38)."""
    lit = p.energy > 0.05
    iron(k, lib.arc_band(0.17, 0.215, 0, 360, height=0.055, n=6), (0, 0, 0.13),
         colour="obsidian", name="crown_band")
    bronze(k, lib.arc_band(0.18, 0.222, 0, 360, height=0.018, n=6), (0, 0, 0.135), name="crown_trim")
    # Five spikes (odd count, longest in middle, outer at x +-0.30, z +0.38)
    spikes = (
        (-0.30, 0.04, 0.38, 0.044),
        (-0.16, -0.06, 0.58, 0.052),
        (0.0,   -0.12, 0.80, 0.064),
        (0.16,  -0.06, 0.58, 0.052),
        (0.28,  0.04, 0.38, 0.044),
    )
    for idx, (tx, ty, tz, w) in enumerate(spikes):
        bx = tx * 0.52
        by = ty - 0.03
        sp = ((bx, by, 0.14, w * 0.72, 0.022),
              (bx + (tx - bx) * 0.55, by + 0.02, 0.14 + (tz - 0.14) * 0.50, w, 0.026),
              (tx, ty + 0.06, tz, 0.003, 0.003))
        iron(k, lib.sweep(sp, 10, up=(0, -1, 0.15), shape="blade"),
             colour="obsidian" if idx == 2 else "navy", name="crown_spike")
        bronze(k, lib.sweep(((bx, by - 0.018, 0.16, 0.014, 0.011),
                             (tx * 0.94, ty + 0.030, tz * 0.94, 0.005, 0.005)),
                            8, up=(0, -1, 0.15), shape="blade"),
               colour="gold_light" if idx == 2 else "gold", name="crown_spike_trim")
    if lit:
        k.glow(lib.flat(((0, -0.042), (0.028, 0), (0, 0.042), (-0.028, 0))),
               "cyan", (0, -0.215, 0.165), (90, 0, 0), name="crown_gem")
        k.glow(lib.flat(((0, -0.020), (0.014, 0), (0, 0.020), (-0.014, 0))),
               "cyan_core", (0, -0.220, 0.165), (90, 0, 0), name="crown_gem_core")


# --- props per role (in agent space, section 6.3 & 6.4) -------------------------

def prop_designer(k, p):
    """Pair of iron dividers (0.30) + hanging diamond-cut plate of light (0.32 x 0.36)."""
    lit = p.energy > 0.05
    # Iron dividers in left hand
    x, y, z = p.hands[-1]
    spread = 18.0 + (12.0 * abs(p.strike) if p.state == "work" else 0.0)
    with k.at((x, y - 0.03, z), (24 - p.droop, -34, 0)):
        bronze(k, lib.box(0.042, 0.042, 0.042, 0.006, 1), (0, 0, 0.12), (0, 0, 45), name="div_hinge")
        for s in (-1, 1):
            with k.at((0, 0, 0.12), (0, s * spread, 0)):
                leg = ((0, 0, 0, 0.014, 0.012), (0, 0, -0.28, 0.002, 0.002))
                iron(k, lib.sweep(leg, 6, up=(0, 1, 0), shape="blade"), colour="obsidian", name="div_leg")
                if lit:
                    k.glow(lib.gem(((0, -0.30, 0), (0.012, -0.24, 0)), 4), "cyan_core", name="div_tip")

    # Hanging diamond-cut plate of light (0.32 x 0.36)
    w, h = 0.32, 0.36
    hw, hh = w / 2, h / 2
    plate_out = ((0, hh), (hw, hh * 0.45), (hw, -hh * 0.45), (0, -hh), (-hw, -hh * 0.45), (-hw, hh * 0.45))
    with k.at((0.46, -0.27, 0.90 + p.lift + 0.5 * p.hand_z - 0.004 * p.droop),
              (80, -p.droop, 12)):
        if lit:
            k.card(lib.halo_card(plate_out, 8 * PX), "cyan", 0.24, (0, 0, -0.02), name="plate_halo")
            k.holo(lib.flat(plate_out), "cyan_deep", 0.48, name="plate")
            edge = plate_out + (plate_out[0],)
            k.glow(lib.stroke(edge, 0.016), "cyan", (0, 0, 0.003), name="plate_edge")
            k.glow(lib.stroke(edge, 0.007), "cyan_core", (0, 0, 0.005), name="plate_edge_core")
            # Sharp 4-point star cut into plate; in work, grows with stabs, flashes at 0.85, clears at 0.95
            star_a = 1.0
            star_s = 1.0
            if p.state == "work":
                if p.t >= 0.93:
                    star_a = 0.0
                elif p.t >= 0.80:
                    star_s = 1.18
                    star_a = 1.0
                elif p.t >= 0.58:
                    star_s = 1.0
                elif p.t >= 0.20:
                    star_s = 0.62
                else:
                    star_s = 0.25
            if star_a > 0.05:
                r_out, r_in = 0.115 * star_s, 0.028 * star_s
                star = ((0, r_out), (r_in, r_in), (r_out, 0), (r_in, -r_in),
                        (0, -r_out), (-r_in, -r_in), (-r_out, 0), (-r_in, r_in))
                k.glow(lib.stroke(star + (star[0],), 0.018), "cyan_core", (0, 0, 0.008),
                       bright=star_a, name="plate_star")
        else:
            # Dark dead iron frame in error state
            iron(k, lib.flat(plate_out), colour="void", name="plate_dead")
            edge = plate_out + (plate_out[0],)
            iron(k, lib.stroke(edge, 0.016), (0, 0, 0.003), colour="navy", name="plate_edge_dead")


def prop_tester(k, p):
    """Three-pronged probe (0.40) with a caged vial of violet."""
    lit = p.energy > 0.05
    x, y, z = p.hands[1]
    tilt = (22 * p.strike if p.state == "work" else 0.0) + p.droop * 1.4
    with k.at((x + 0.03, y - 0.04, z + 0.02), (p.droop * 0.4, tilt, 0)):
        # Shaft & three sharp prongs at top
        iron(k, lib.sweep(((0, 0, -0.18, 0.020, 0.018), (0, 0, 0.22, 0.024, 0.020)),
                          6, up=(0, 1, 0), shape="blade"), colour="obsidian", name="probe_shaft")
        for s in (-1, 0, 1):
            pr = ((s * 0.03, 0, 0.16, 0.014, 0.012),
                  (s * 0.095, 0, 0.28, 0.012, 0.010),
                  (s * 0.075, 0, 0.36 if s == 0 else 0.31, 0.003, 0.003))
            iron(k, lib.sweep(pr, 6, up=(0, 1, 0), shape="blade"), colour="navy", name="probe_prong")
        # Caged violet vial centred at z=0.04
        for idx in range(4):
            ang = idx * 90.0 + 45.0
            with k.at(rot=(0, 0, ang)):
                rib = ((0.085, 0, -0.09, 0.012, 0.010),
                       (0.115, 0, 0.04, 0.014, 0.012),
                       (0.085, 0, 0.16, 0.012, 0.010))
                iron(k, lib.sweep(rib, 6, up=(1, 0, 0), shape="blade"), colour="obsidian", name="vial_cage")
        bronze(k, lib.arc_band(0.07, 0.095, 0, 360, height=0.018, n=6), (0, 0, 0.15), name="vial_cap")
        bronze(k, lib.arc_band(0.07, 0.095, 0, 360, height=0.018, n=6), (0, 0, -0.10), name="vial_base")
        if lit:
            boil = 1.0 + (0.35 * abs(p.strike) if p.state == "work" else 0.0)
            k.halo((0, 0, 0.03), circle(0.08), 8, "violet", 0.36, behind=0.10, name="vial_halo")
            k.crystal(lib.gem(((0, -0.085, 0), (0.085, 0.0, 0), (0.075, 0.08, 1), (0, 0.14, 0)), 6),
                      "violet", bright=min(1.0, 0.85 * boil), name="vial_liquid")
            if p.state == "work":
                for q in range(3):
                    u = (p.t * 2.0 + q / 3.0) % 1.0
                    k.glow(lib.ball(8, 6), "violet_light",
                           (0.04 * math.cos(q * 2.1), -0.06, -0.05 + 0.18 * u),
                           scale=0.018 * math.sin(math.pi * u), name="vial_bubble")
        else:
            iron(k, lib.gem(((0, -0.08, 0), (0.08, 0.0, 0), (0, 0.13, 0)), 6),
                 colour="void", name="vial_dead")


def prop_implementer(k, p):
    """Hammer with wedge head (0.22 x 0.14) on 0.36 shaft + glowing billet + embers on strike."""
    lit = p.energy > 0.05
    # Hammer in right hand (angled boldly outward so "block and hammer" silhouette reads clearly)
    x, y, z = p.hands[1]
    swing = (42.0 * p.strike if p.state == "work" else 22.0) + p.droop * 1.2
    with k.at((x + 0.06, y - 0.04, z + 0.06), (0, swing, 14)):
        # 0.36 shaft
        iron(k, lib.box(0.040, 0.040, 0.38, 0.005, 1), (0, 0, 0.12), colour="navy", name="hammer_shaft")
        bronze(k, lib.box(0.050, 0.050, 0.042, 0.005, 1), (0, 0, -0.08), name="hammer_pommel")
        # Wedge head 0.22 x 0.14 at top of shaft (z=+0.29)
        head_out = ((-0.12, -0.075), (0.09, -0.075), (0.14, 0.0), (0.09, 0.075), (-0.12, 0.075))
        iron(k, lib.prism(head_out, -0.072, 0.072, 0.006, 1), (0.01, 0, 0.29), (90, 0, 0),
             colour="navy", name="hammer_head")
        bronze(k, lib.box(0.040, 0.155, 0.152, 0.005, 1), (-0.10, 0, 0.29), colour="gold_light", name="hammer_face")
        if lit:
            k.glow(lib.box(0.12, 0.154, 0.022, 0), "cyan", (0, 0, 0.29), name="hammer_vein")
            k.glow(lib.box(0.10, 0.158, 0.010, 0), "cyan_core", (0, 0, 0.29), name="hammer_vein_core")

    # Glowing billet floating over left/front forge cradle
    bx, by, bz = 0.45, -0.26, 0.68 + p.lift + 0.4 * p.hand_z
    hit = p.state == "work" and p.strike > 0.70
    stretch = 1.25 if hit else 1.0
    if lit:
        k.halo((bx, by, bz), ((-0.10, -0.04), (0.10, -0.04), (0.10, 0.04), (-0.10, 0.04)),
               9 if hit else 6, "cyan", 0.44 if hit else 0.28, behind=0.10, name="billet_halo")
        k.crack(lib.box(0.20 * stretch, 0.08, 0.075, 0.005, 1), "obsidian", "cyan", "cyan_core",
                1.0 if hit else 0.78, (bx, by, bz), (0, p.droop * 0.5, 18),
                scale=10.0, width=0.07, metallic=0.35, roughness=0.35, name="billet")
        if hit:
            k.glow(lib.box(0.18 * stretch, 0.085, 0.022, 0), "cyan_core", (bx, by, bz + 0.01),
                   (0, 0, 18), name="billet_flash")
            # Six embers bursting from the hammer blow
            for q in range(6):
                ang = math.radians(15 + q * 30)
                r = 0.10 + 0.06 * (q % 2)
                k.glow(lib.gem(((0, -0.025, 0), (0.016, 0, 0), (0, 0.025, 0)), 4),
                       "cyan_core" if q % 2 == 0 else "cyan",
                       (bx + r * math.cos(ang), by - 0.06, bz + 0.06 + r * math.sin(ang)),
                       name="forge_ember")
    else:
        iron(k, lib.box(0.20, 0.08, 0.075, 0.005, 1), (bx, by, bz), (0, p.droop, 18),
             colour="void", name="billet_dead")


def prop_reviewer(k, p):
    """Triangular lens frame (side 0.34) at x=0.38 + slab of verdicts in left hand."""
    lit = p.energy > 0.05
    x, y, z = p.hands[1]
    with k.at((x, y - 0.02, z), (0, p.droop * 1.2, 10)):
        # Iron handle
        iron(k, lib.box(0.036, 0.036, 0.19, 0.005, 1), (0, 0, 0.02), (0, 0, 45),
             colour="obsidian", name="lens_handle")
        # Triangular lens frame (side 0.34) centred at z=+0.26
        r_tri = 0.34 / math.sqrt(3.0)
        tri = tuple((r_tri * math.cos(math.radians(90 + 120 * q)),
                     r_tri * math.sin(math.radians(90 + 120 * q))) for q in range(3))
        tri_loop = tri + (tri[0],)
        with k.at((0, 0, 0.28), (90, 0, 0)):
            iron(k, lib.stroke(tri_loop, 0.036), colour="obsidian", name="tri_frame")
            bronze(k, lib.stroke(tri_loop, 0.016), (0, 0, 0.008), name="tri_trim")
            if lit:
                k.holo(lib.flat(tri), "cyan", 0.22, name="tri_glass")
                k.glow(lib.stroke((tri[0], (tri[1][0] * 0.5, tri[1][1] * 0.5)), 0.010),
                       "cyan_core", (0, 0, 0.006), name="tri_glint")
            else:
                k.holo(lib.flat(tri), "obsidian", 0.35, name="tri_glass_dead")
        near = behind_lens(p)
        if near:
            eye(k, p, near, ((near * 0.080 - x) * 0.55, -0.012, 0.28), 1.55)

    # Slab of verdicts in left hand
    ax, ay, az = p.hands[-1]
    slab_out = ((-0.10, -0.13), (0.10, -0.13), (0.115, 0.0), (0.10, 0.13),
                (-0.10, 0.13), (-0.115, 0.0))
    with k.at((ax - 0.02, ay - 0.07, az + 0.07), (60, -4 + p.droop, -6)):
        iron(k, lib.prism(slab_out, -0.012, 0.012, 0.004, 1), colour="obsidian", name="verdict_slab")
        bronze(k, lib.stroke(slab_out + (slab_out[0],), 0.014), (0, 0, 0.013), name="slab_trim")
        if lit:
            burned = 2 if p.state != "work" else min(4, 1 + int(p.t * 4))
            for q in range(4):
                on = q < burned
                ry = 0.075 - 0.050 * q
                k.glow(lib.flat(((-0.07, -0.010), (0.07, -0.010), (0.07, 0.010), (-0.07, 0.010))),
                       "cyan_core" if (on and q == burned - 1 and p.state == "work") else ("cyan" if on else "navy"),
                       (0, ry, 0.015), bright=1.0 if on else 0.4, name="verdict_line")


def prop_artist(k, p):
    """Ritual brush-blade (0.62) + ring of four pigment shards + work triangle of light."""
    lit = p.energy > 0.05
    ang = math.radians(56 - (16 * math.sin(TAU * p.t) if p.state == "work" else 0.0))
    if p.droop:
        ang = math.radians(22)
    d = Vector((math.cos(ang), 0, math.sin(ang)))
    grip = Vector(p.hands[1]) + Vector((0, -0.045, 0))
    tail, tip = grip - d * 0.19, grip + d * 0.30

    def along(a, b, *stops):
        return tuple((*(a + (b - a) * u), w, w) for u, w in stops)

    iron(k, lib.sweep(along(tail, tip, (0, 0.006), (0.2, 0.018), (0.7, 0.020), (1, 0.024)),
                      10, up=(0, 1, 0), shape="blade"), colour="obsidian", name="brush_shaft")
    bronze(k, lib.sweep(along(tip - d * 0.04, tip + d * 0.02, (0, 0.026), (1, 0.028)),
                        4, up=(0, 1, 0), shape="blade"), name="brush_collar")
    if lit:
        k.glow(lib.sweep(along(tip + d * 0.01, tip + d * 0.11, (0, 0.026), (0.4, 0.034), (1, 0.002)),
                         8, up=(0, 1, 0), shape="blade"), "violet", name="brush_blade")
        k.glow(lib.sweep(along(tip + d * 0.02, tip + d * 0.10, (0, 0.012), (0.5, 0.014), (1, 0.002)),
                         6, up=(0, 1, 0), shape="blade"), "cyan_core", (0, -0.008, 0), name="brush_blade_core")
        k.halo(tuple(tip + d * 0.05), circle(0.025), 4, "cyan", 0.32, behind=0.05, name="brush_halo")
    else:
        iron(k, lib.sweep(along(tip + d * 0.01, tip + d * 0.10, (0, 0.024), (1, 0.002)),
                          6, up=(0, 1, 0), shape="blade"), colour="void", name="brush_dead")

    # Work: three straight slashes carve a triangle of light (violet to cyan), bursts into shards
    if p.state == "work" and lit:
        pts = ((0.30, -0.36, 0.84), (0.46, -0.36, 1.08), (0.52, -0.36, 0.82))
        if p.t < 0.78:
            # Draw edges 0->1, 1->2, 2->0 progressively
            segs = [(pts[0], pts[1], 0.10, "violet"),
                    (pts[1], pts[2], 0.36, "cyan"),
                    (pts[2], pts[0], 0.62, "cyan_core")]
            for a, b, start, col in segs:
                if p.t >= start:
                    u = min(1.0, (p.t - start) / 0.16)
                    end = lerp(a, b, u)
                    k.glow(lib.sweep(((*a, 0.018, 0.018), (*end, 0.018, 0.018)), 4, 6, up=(0, 1, 0)),
                           col, name="slash_line")
        else:
            # Burst into sharp flying shards (p=0.78..1.0)
            bu = (p.t - 0.78) / 0.22
            cx, cy, cz = 0.43, -0.36, 0.92
            for q in range(6):
                a = math.radians(q * 60 + 15)
                r = 0.07 + 0.12 * bu
                k.glow(lib.gem(((0, -0.028 * (1 - 0.5 * bu), 0), (0.018, 0, 0),
                                (0, 0.028 * (1 - 0.5 * bu), 0)), 4),
                       "cyan_core" if q % 2 == 0 else "violet",
                       (cx + r * math.cos(a), cy, cz + r * math.sin(a)),
                       bright=1.0 - 0.6 * bu, name="slash_shard")

    # Ring of four pigment shards by left hand
    lx, ly, lz = p.hands[-1]
    with k.at((lx - 0.03, ly - 0.05, lz + 0.06), (36, -6 + p.droop, 0)):
        iron(k, lib.arc_band(0.105, 0.125, 0, 360, height=0.014, n=8), colour="obsidian", name="pigment_ring")
        cols = ("cyan", "violet", "gold", "cyan_core")
        for q, col in enumerate(cols):
            a = math.radians(q * 90 + (90 * p.t if p.state != "error" else 0))
            loc = (0.115 * math.cos(a), 0.115 * math.sin(a), 0.016)
            if lit:
                k.glow(lib.gem(((0, -0.028, 0), (0.024, 0, 0), (0, 0.028, 0)), 4), col, loc, name="pigment")
            else:
                iron(k, lib.gem(((0, -0.024, 0), (0.020, 0, 0), (0, 0.024, 0)), 4), loc,
                     colour="navy", name="pigment_dead")


def prop_lead(k, p):
    """Sceptre: burning core (r=0.09) in an iron claw at z=1.00, with two segmented rings."""
    lit = p.energy > 0.05
    rx, ry, rz = p.hands[1]
    cx, cy, cz = rx + 0.12, ry - 0.05, max(0.84, rz + 0.24)
    if p.state == "done":
        cz = 0.96 + 0.10 * p.lift
    with k.at((cx, cy, cz), (0, p.droop * 1.1, 0)):
        # Sceptre iron shaft + 3-pronged iron claw cradling the burning core
        iron(k, lib.box(0.034, 0.034, 0.42, 0.005, 1), (0, 0, -0.26), (0, 0, 45),
             colour="obsidian", name="sceptre_shaft")
        bronze(k, lib.box(0.044, 0.044, 0.03, 0.005, 1), (0, 0, -0.08), (0, 0, 45), name="sceptre_collar")
        for idx in range(3):
            with k.at(rot=(0, 0, idx * 120 + 30)):
                claw = ((0.03, 0, -0.09, 0.016, 0.014),
                        (0.12, 0, -0.01, 0.018, 0.014),
                        (0.09, 0, 0.11, 0.004, 0.004))
                iron(k, lib.sweep(claw, 8, up=(1, 0, 0), shape="blade"), colour="navy", name="sceptre_claw")

        # Burning core r=0.09
        if lit:
            k.halo((0, 0, 0), circle(0.08), 10, "cyan", 0.38, behind=0.10, name="sceptre_halo")
            k.crystal(lib.gem(((0, -0.095, 0), (0.085, 0, 0), (0, 0.095, 0)), 6), "cyan", name="sceptre_core")
            k.glow(lib.gem(((0, -0.05, 0), (0.045, 0, 0), (0, 0.05, 0)), 4), "cyan_core", name="sceptre_hot")
        else:
            iron(k, lib.gem(((0, -0.09, 0), (0.08, 0, 0), (0, 0.09, 0)), 6), colour="void", name="sceptre_dead")

        # Two 6-segment rings around the core (60 deg turn = exact 6-fold symmetry)
        turn = 60.0 * snap_step(p.t, 0.15, 0.18, 0.10) if lit else 0.0
        for s_dir, rot in ((1, (26, -16, 0)), (-1, (-22, 20, 0))):
            with k.at((0, 0, 0), rot):
                with k.at(rot=(0, 0, s_dir * turn)):
                    for seg in range(6):
                        a0 = seg * 60 + 10
                        a1 = (seg + 1) * 60 - 10
                        iron(k, lib.arc_band(0.13, 0.155, a0, a1, height=0.016, n=4),
                             (0, 0, -0.008), colour="obsidian", name="sceptre_ring")
                        if lit:
                            k.glow(lib.arc_band(0.125, 0.136, a0 + 3, a1 - 3, height=0.008, n=3),
                                   "cyan", (0, 0, -0.004), name="sceptre_ring_glow")

    # Work: three bolts leave in a fan, stop, and are drawn back into the core together
    if p.state == "work" and lit:
        # Out fast (0.18..0.34), hold (0.34..0.58), draw back together (0.58..0.82)
        if 0.16 <= p.t <= 0.86:
            if p.t < 0.34:
                u = (p.t - 0.16) / 0.18
                dist = 0.42 * (u * u)
            elif p.t < 0.58:
                dist = 0.42
            else:
                u = (p.t - 0.58) / 0.28
                dist = 0.42 * (1.0 - u * u)
            for ang_deg in (155, 115, 75):
                a = math.radians(ang_deg)
                bx = cx + dist * math.cos(a)
                bz = cz + dist * math.sin(a)
                # Keep inside frame & clear of glyph box
                bx = min(bx, 0.30) if bz > 1.45 else bx
                k.glow(lib.gem(((0, -0.052, 0), (0.024, 0, 0), (0, 0.052, 0)), 4),
                       "cyan", (bx, cy - 0.08, bz), (0, ang_deg - 90, 0), name="bolt")
                k.glow(lib.gem(((0, -0.028, 0), (0.012, 0, 0), (0, 0.028, 0)), 4),
                       "cyan_core", (bx, cy - 0.09, bz), (0, ang_deg - 90, 0), name="bolt_core")


HATS = {
    "designer": hat_designer,
    "tester": hat_tester,
    "implementer": hat_implementer,
    "reviewer": hat_reviewer,
    "artist": hat_artist,
    "lead": hat_lead,
}
PROPS = {
    "designer": prop_designer,
    "tester": prop_tester,
    "implementer": prop_implementer,
    "reviewer": prop_reviewer,
    "artist": prop_artist,
    "lead": prop_lead,
}


# --- glyphs (section 3.3: 18-20 px high, void outline, two short spikes beside it) -

def _px(points):
    return tuple((x * PX, y * PX) for x, y in points)


def _side_spikes(k, colour, bright=1.0, offset_x=11.5):
    """Two short Tal'darim spikes flanking the glyph frame."""
    for s in (-1, 1):
        ox = s * offset_x
        out = ((ox, -3.5), (ox + s * 4.5, 0.0), (ox, 3.5))
        inn = ((ox + s * 0.6, -2.0), (ox + s * 3.2, 0.0), (ox + s * 0.6, 2.0))
        k.glow(lib.flat(_px(out)), "void", (0, 0, 0.0), name="glyph_spike_bg")
        k.glow(lib.flat(_px(inn)), colour, (0, 0, 0.015), bright=bright, name="glyph_spike")


def glyph(k, p):
    if p.state not in ("talk", "done", "error"):
        return
    centre = lib.RIGHT * (46 * PX) + lib.UP * (136 * PX) + lib.BACK * 3
    with k.at(centre, lib.CAM_DEG):
        if p.state == "talk":
            _side_spikes(k, "cyan", offset_x=11.5)
            for grow, colour, z in ((0, "void", 0), (1.5, "cyan", 0.01), (3, "navy", 0.02)):
                k.glow(lib.flat(_px(rounded(21 - 2 * grow, 15 - 2 * grow, 3.0 - grow * 0.5))),
                       colour, (0, 2 * PX, z), name="bubble_shell")
                k.glow(lib.flat(_px(((-7 + grow, -4), (-7 + grow * 0.75, -10 + grow * 1.9),
                                     (0.5 - grow, -4)))), colour, (0, 0, z), name="bubble_tail")
            lit = int(p.t * 3 + 0.001) % 3
            for q in range(3):
                on = q == lit
                k.glow(lib.flat(_px(circle(2.4 if on else 1.5, 8))),
                       "cyan_core" if on else "slate_light", ((q - 1) * 5.2 * PX, 2 * PX, 0.03),
                       name="bubble_dot")
        elif p.state == "done" and p.t >= 0.16:
            # Grows over p 0.2..0.5, then holds
            if p.t < 0.50:
                u = (p.t - 0.16) / 0.34
                size = 0.38 + 0.72 * min(1.0, u)
                if u > 0.85:
                    size = 1.10 - 0.10 * ((u - 0.85) / 0.15)
            else:
                size = 1.0
            with k.at(scale=size):
                _side_spikes(k, "success", offset_x=10.5)
                k.glow(lib.stroke(_px(((-8.6, 1.6), (-2.5, -5.0), (8.8, 9.0))), 7.4 * PX),
                       "void", name="check_outline")
                k.glow(lib.stroke(_px(((-7.5, 0.4), (-2.5, -5.0), (7.8, 7.8))), 4.4 * PX),
                       "success", (0, 0, 0.01), name="check")
        elif p.state == "error":
            b = 1.0 if p.t < 0.5 else 0.6
            _side_spikes(k, "error", bright=b, offset_x=10.0)
            for size, colour, z, bright in ((10.0, "void", 0, 1.0), (8.2, "error", 0.01, b)):
                k.glow(lib.flat(_px(((0, -size), (size, 0), (0, size), (-size, 0)))), colour,
                       (0, 0, z), bright=bright, name="alert")
            k.glow(lib.flat(_px(((-1.0, -0.6), (1.0, -0.6), (1.6, 5.2), (-1.6, 5.2)))), "void",
                   (0, 0, 0.02), name="alert_bar")
            k.glow(lib.flat(_px(circle(1.5, 10))), "void", (0, -3.4 * PX, 0.02), name="alert_dot")


# --- everything together --------------------------------------------------------

def build(k, i, n):
    _, role, state = k.sprite.split("_")
    p = make_pose(role, state, i, n)
    # Shadow card (no hover crimson glow in error state!)
    k.ground(circle(0.16, 6), 6, 0.42, circle(0.04, 6) if p.energy > 0.05 else None, 0.24)
    with k.at((p.shift, 0, 0), (0, 0, FACING + p.yaw)):
        with k.at((0, 0, p.body_z), (p.lean, 0, 0)):
            body(k, p)
            with k.at((HEAD[0], HEAD[1], HEAD[2] + p.head_z - p.body_z),
                      (HEAD_BACK - p.lean * 0.6 + p.nod, p.roll, 0)):
                head(k, p)
                HATS[role](k, p)
        with k.at((0, 0, p.hand_z)):
            for s in (-1, 1):
                hand(k, p, s)
            PROPS[role](k, p)
        # Rising celebratory embers in 'done' state (fading by p=0.85)
        if p.embers > 0.05:
            for q in range(6):
                ang = math.radians(q * 60 + 20)
                r = 0.28 + 0.18 * (1.0 - p.embers)
                ez = 0.55 + 0.85 * (1.0 - p.embers) + 0.08 * (q % 2)
                s = 0.026 * p.embers
                k.glow(lib.gem(((0, -s * 1.4, 0), (s * 0.8, 0, 0), (0, s * 1.4, 0)), 4),
                       "cyan_core" if q % 2 == 0 else "cyan",
                       (r * math.cos(ang), r * math.sin(ang), ez),
                       bright=p.embers, name="done_ember")
    glyph(k, p)
