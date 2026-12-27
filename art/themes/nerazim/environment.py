"""Furniture and architectural sprites for the Nerazim floor."""
from math import cos, pi, sin, tau

import lib

from .shapes import arc, bone, cloth, moon, oval, reed, sheet, smoke, wave


def square(half):
    return ((-half, -half), (half, -half), (half, half), (-half, half))


def tile_base(k):
    k.floor(lib.flat(square(0.75)), "void", name="Grout")
    slab = lib.prism(square(0.484), 0.0, 0.012, 0.008, 1)
    for x in (-1, 0, 1):
        for y in (-1, 0, 1):
            k.floor(slab, "obsidian", (x, y, 0), name="Slab")
    stud = moon(0.021, 0.018, 100, 0.012)
    for side in (-0.5, 0.5):
        for loc, turn in (((side, 0, 0.017), 90), ((0, side, 0.017), 0)):
            bone(k, stud, loc, (0, 0, turn), colour="gold_deep", name="Crescent stud")
    rim = lib.rounded(0.84, 0.84, 0.06, 8)
    k.floor(lib.flat(rim), "navy", (0, 0, 0.013), name="Worn border")
    inner = lib.rounded(0.81, 0.81, 0.06, 8)
    k.floor(lib.prism(inner, 0, 0.006, 0.003, 1), ("obsidian", "navy", 0.20),
            (0, 0, 0.0135), name="Inset stone")


def tile_floor_a(k, i, n):
    tile_base(k)
    for r in (0.62, 0.653):
        stroke = lib.stroke(arc(r, 109, 161), 0.012, True)
        k.floor(stroke, "navy", (0.36, -0.36, 0.020), name="Hairline inlay")


def tile_floor_b(k, i, n):
    tile_base(k)
    k.floor(lib.flat(lib.crescent(0.30, 0.09, 111, 32)), ("navy", "slate", 0.24),
            (-0.012, 0.025, 0.020), (0, 0, -32), name="Moon inlay")
    for j in range(3):
        k.floor(lib.flat(lib.circle(0.016 - j * 0.002, 12)), ("navy", "slate", 0.48),
                (-0.13 - 0.06*j, 0.105 - 0.04*j, 0.020), name="Inlay dot")


def tile_floor_glow(k, i, n):
    tile_base(k)
    p = i / n
    for j in range(4):
        t = (p - j / 4) % 1
        bright = 0.82 + 0.16 * wave(t)
        with k.at(rot=(0, 0, j * 90)):
            line = ((0.15, 0.035), (0.253, 0.056), (0.32, 0.016), (0.40, 0), (0.483, 0))
            k.floor(lib.stroke(line, 0.040), "void", (0, 0, 0.021), name="Dark channel")
            k.glow(lib.stroke(line[:-1], 0.026 + 0.007 * wave(t)), "cyan",
                   (0, 0, 0.022), bright=bright, name="Energy channel")
            k.glow(lib.stroke(((0.394,0),line[-1]), 0.021), "cyan",
                   (0, 0, 0.022), bright=0.87, name="Channel terminal")
            x = 0.295 + 0.116 * t
            pulse = ((x - 0.035, max(0, 0.41-x) * 0.18), (x, max(0, 0.39-x) * 0.11),
                     (min(x + 0.035, 0.484), 0))
            k.holo(lib.stroke(pulse, 0.034, True), "cyan_core", sin(pi * t),
                   (0, 0, 0.024), name="Travelling light")
    for j, (r, a, b, x, y) in enumerate(((0.25, 16, 156, -0.025, 0.016),
                                          (0.20, 198, 308, 0.022, -0.021))):
        points = arc(r, a, b)
        k.floor(lib.stroke(points, 0.052, True), "void", (x, y, 0.025), name="Ring recess")
        k.glow(lib.stroke(points, 0.027, True), "cyan", (x, y, 0.026),
               bright=0.76 + 0.20 * wave(p + j / 3), name="Broken ring")
    smoke(k, (0.06 * wave(p), -0.04, 0.029), 0.36, 0.045, p, 0.29,
          "Ring mist", angle=30, horizontal=True)


def front(x):
    return -0.14 - 0.20 * (1 - (x + 0.32) ** 2 / 1.8) + 0.05 * x


def desk(k, i, n):
    xs = tuple(-0.98 + 1.96 * j / 32 for j in range(33))
    edge = tuple((x, front(x)) for x in xs)
    back = tuple((x, front(x) + 0.38 - 0.08*x) for x in reversed(xs))
    k.ground(edge + back, reach_px=5, alpha=0.48)
    k.lit(lib.prism(edge + back, 0.338, 0.42, 0.019, 3),
          ("slate", "slate_light", 0.26), roughness=0.78, name="Crescent slab")
    bone(k, reed(tuple((x, y - 0.004, 0.398, 0.009, 0.015) for x, y in edge[1::4]),
                 section=6, samples=36, up=(0, 0, 1)), name="Inlaid front rim")
    for x, sign in ((-0.64, -1), (0.63, 1)):
        ctrl = ((x + sign * 0.15, 0.015, 0.36, 0.065, 0.056),
                (x, 0.025, 0.28, 0.078, 0.054),
                (x - sign * 0.15, 0.01, 0.15, 0.066, 0.055),
                (x - sign * 0.09, -0.06, 0.044, 0.070, 0.053))
        k.lit(reed(ctrl), "navy", roughness=0.75, name="Curved stone rib")
        with k.at((x - sign * 0.09, -0.06, 0.035)):
            bone(k, moon(0.100, 0.052, 103, 0.044), rot=(0, 0, 165 if sign < 0 else 28),
                 colour="gold_deep", name="Rib foot ferrule")
    def drape(t, x):
        f = sin(pi * t / 2)
        hem = 0.12 + 0.038*sin(x*67) + 0.018*cos(x*119)
        return (x + 0.028*f, front(x) + 0.12*(1-f) - 0.037*f + 0.020*sin(x*60)*f,
                (0.426 + 0.010*sin(x*60))*(1-f*f) + hem*f*f)
    cols = [-0.86 + 0.285*j/14 for j in range(15)]
    lining = [[drape(t, x) for x in cols] for t in (0, 0.13, 0.24, 0.34, 0.44, 0.54, 0.63)]
    hem = [[drape(t, x) for x in cols] for t in (0.63, 0.72, 0.82, 0.92, 1)]
    cloth(k, sheet(lining), "violet_cloth", name="Draped runner")
    k.veil(sheet(hem), "violet_cloth", 1, fade=(0.105, 0.237), roughness=0.8, name="Torn hem")
    for x in (-0.822, -0.66):
        ctrl = [(*drape(t, x), 0.008, 0.003) for t in (0, .22, .39, .53, .64, .70)]
        bone(k, reed(ctrl, up=(1, 0, 0), section=6), colour="gold_deep", name="Runner thread")
    with k.at((0.71, -0.14, 0.418)):
        bone(k, lib.lathe(((0, 0), (0.049, 0), (0.089, 0.037), (0.074, 0.043),
                          (0.05, 0.012), (0, 0.012))), name="Ember bowl")
        k.crystal(lib.gem(((0.039, 0.022, 1), (0.036, 0.05, 1), (0.004, 0.081, 1)), 7),
                  "cyan", name="Bowl ember")
        k.halo((0, 0, 0.06), lib.circle(0.026), 4, "cyan", 0.22, name="Ember haze")
    bone(k, moon(0.11, 0.07, 95, 0.031), (-0.62, -0.15, 0.437), (0, 0, 160),
         name="Projection cradle")


def desk_screen_on(k, i, n):
    p = i / n
    with k.at((-0.62, -0.15, 0.82), (90, 0, 20)):
        def left(y):
            return -0.310 + 0.088 * (y / 0.23)**2
        edge = tuple((left(y), y) for y in (0.23 - 0.46*j/24 for j in range(25)))
        body = edge + ((0.175, -0.23), (0.175, 0.23))
        k.holo(lib.flat(body), "cyan_deep", 0.49, name="Light parchment")
        k.holo(lib.stroke(edge, 0.018, True), "cyan_core", 0.94,
               (0, 0, 0.002), name="Crescent binding")
        for j in range(5):
            y = -0.229 + j * 0.092
            dy = 0.016 * wave(p - j*0.14)
            rag = 0.308 - 0.020 * ((j + 1) % 3)
            outline = ((0.174, y), (0.25, y + 0.007), (rag, y+0.025+dy),
                       (0.285, y+0.036+dy), (rag, y+0.064+dy), (0.174, y+0.089))
            k.holo(lib.flat(outline), "cyan_deep", 0.48, name="Ragged end")
            k.holo(lib.stroke(outline[1:5], 0.012, True), "cyan", 0.56,
                   (0, 0, 0.002), name="Fluttering edge")
        lengths = (0.22, 0.17, 0.24, 0.15, 0.20, 0.13, 0.24)
        for j, length in enumerate(lengths):
            t = (j/7 + p) % 1
            y = -0.194 + 0.385*t
            fade = min(1, t*9, (1-t)*9)
            k.holo(lib.stroke(((-0.013, y), (length-0.045, y), (length, y+0.011)), 0.018, True),
                   "cyan_core", 0.85*fade, (0, 0, 0.005), name="Drifting text")
        k.holo(lib.flat(lib.crescent(0.11, 0.039, 105)), "cyan_core", 0.92,
               (-0.134, 0.012, 0.007), (0, 0, 162), name="Moon dial")
        for j in range(4):
            k.holo(lib.flat(lib.circle(0.009, 12)), "violet_light", 0.65 + 0.22*wave(p-j/4),
                   (-0.15 + 0.026*j, -0.112, 0.007), name="Dial tick")


def nexus_core(k, i, n):
    p = i/n
    k.ground(lib.circle(1.33), reach_px=7, alpha=0.54)
    for x, y, r, z, h in ((0, 0, 1.35, 0, 0.116), (-0.12, 0.018, 0.95, 0.113, 0.127)):
        profile = ((0, 0), (r*0.96, 0), (r, 0.021), (r*0.985, h-0.017),
                   (r*0.95, h), (0, h))
        k.lit(lib.lathe(profile, n=60), ("navy", "slate", 0.52), (x, y, z),
              roughness=0.81, name="Worn stone step")
        for j in range(3):
            c = lib.arc_band(r*0.907, r*0.919, 27 + j*120, 115 + j*120, n=20)
            bone(k, c, (x, y, z+h+0.002), colour="gold_deep", name="Terrace inscription")
    shell = (
        ((-0.88, 0.27, 0.21, 0.13, 0.095), (-1.02, 0.32, 0.82, 0.20, 0.11),
         (-1.02, 0.31, 1.53, 0.19, 0.086), (-0.71, 0.26, 2.19, 0.14, 0.068),
         (-0.19, 0.21, 2.50, 0.065, 0.024), (0.045, 0.16, 2.55, 0.003, 0.003)),
        ((0.24, 0.49, 0.23, 0.11, 0.10), (0.63, 0.46, 0.48, 0.15, 0.11),
         (0.91, 0.41, 0.92, 0.16, 0.085), (0.84, 0.32, 1.41, 0.09, 0.05),
         (0.57, 0.23, 1.75, 0.004, 0.004)),
        ((0, -0.75, 0.21, 0.13, 0.076), (0.34, -0.83, 0.33, 0.125, 0.08),
         (0.58, -0.77, 0.63, 0.11, 0.06), (0.60, -0.66, 0.92, 0.063, 0.033),
         (0.43, -0.56, 1.15, 0.003, 0.003)),
    )
    for j, ctrl in enumerate(shell):
        bone(k, reed(ctrl, samples=36, section=12, curl=0.37), name=f"Moon rib {j+1}")
        seam = tuple((x, y-th, z, w*0.11, max(0.002, th*0.05)) for x,y,z,w,th in ctrl)
        k.lit(reed(seam, samples=32), "gold_deep", roughness=0.82, name="Weathered rib incision")
    for j in range(4):
        x, z = -0.77 + 0.14*j, 2.24 + 0.067*j
        span = 0.61 - 0.055*j
        rows = [[(x + s*(0.059-0.012*t) + 0.039*t*wave(p-t*0.46+j*0.16),
                  0.236 + 0.04*t + 0.017*cos(4*s+t*5), z-span*t+0.052*t**6*cos(10*s+j))
                 for s in (-1, -.65, -.3, 0, .3, .65, 1)] for t in (0,.2,.4,.6,.8,1)]
        k.veil(sheet(rows), "violet_cloth", 0.92, fade=(z-span-0.025, z-span+0.18),
               roughness=0.8, name="Hanging cloth")
    centre = (-0.045, -0.018, 1.45)
    r = 0.42 * (1 + 0.04*wave(p))
    oval(k, "void", centre, (r,r,r), name="Void orb", roughness=0.44, specular=0.20)
    with k.at(centre, lib.CAM_DEG):
        k.holo(lib.stroke(arc(r * 0.996, 103, 398, 44), 0.017, True), "cyan", 0.90,
               (0, 0, 0.065), name="Thin orbital rim")
        k.holo(lib.stroke(arc(r * 1.015, 360*p, 360*p+63), 0.026, True),
               "cyan_core", 0.88, (0, 0, 0.073), name="Travelling rim light")
        k.card(lib.halo_card(lib.circle(r*0.26), 0.22), "violet", 0.32,
               (-0.059, 0.047, r+0.006), name="Violet light within orb")
    for j in range(7):
        a = tau*(j+p)/7
        z = 0.79 + 0.28 * cos(2*a) + 0.09 * sin(a)
        shard = lib.gem(((0.012,-0.11,1),(0.071,-0.02,1.3),(0.052,0.055,0.8),(0.004,0.115,1)), 5)
        k.lit(shard, ("navy","slate",0.48), (0.79*cos(a),0.66*sin(a),z),
              (24*sin(a),28*cos(a),360*(j+p)/7), roughness=0.76, name="Floating stone")
    for j in range(5):
        t = (p + j/5) % 1
        a = j * 2.4
        smoke(k, ((0.63+0.65*t)*cos(a), (0.63+0.65*t)*sin(a), 0.25-0.12*t),
              0.40+0.2*t, 0.10, p+j/4, 0.34*sin(pi*t), "Step mist", angle=-18+j*13)


def pylon(k, i, n):
    p = i/n
    k.ground(lib.circle(0.20), reach_px=5, alpha=0.48)
    k.lit(lib.lathe(((0,0),(0.18,0),(0.20,0.04),(0.16,0.105),(0,0.13)), n=30),
          ("navy","slate",0.48), roughness=0.84, name="Stone foot")
    ctrl = ((0.04,0,0.05,0.096,0.072),(0.10,0.02,0.39,0.059,0.044),
            (0.115,0.025,0.86,0.040,0.028),(0.054,0,1.21,0.042,0.032),
            (-0.13,-0.035,1.40,0.034,0.025),(-0.28,-0.068,1.445,0.021,0.014),
            (-0.33,-0.081,1.34,0.005,0.005))
    bone(k, reed(ctrl, samples=34), name="Bent staff")
    for j in range(4):
        cloth(k, lib.torus(0.052, 0.014, n=24), "violet_cloth",
              (0.106,0.024,0.474+j*0.043), (13+j*3,-9,16), name="Staff wrap")
    with k.at((-0.29,-0.086,1.37), (5*wave(p),5*wave(p-0.11),0)):
        bone(k, reed(((0,0,0,.014,.013),(0,0,-0.15,.016,.013),
                      (-0.022,0,-0.18,.012,.010))), name="Cage hanger")
        for j in range(2):
            bone(k, moon(0.154, 0.053, 114, 0.032), (0,0,-0.309),
                 (90,0,190 if j else 5), name="Cage crescent")
        flame = lib.gem(((0.027,-0.12,1),(0.091,-0.027,0.9),(0.068,0.061,0.64),
                         (0.004,0.138,0.6)), 8)
        k.crystal(flame, "cyan", (0,-0.012,-0.312), (8*wave(p+0.14),5*wave(p),0),
                  1+0.08*wave(p-0.1), bright=0.85+0.13*wave(p+0.24), name="Caged flame")
        k.halo((0,0,-0.308), lib.circle(0.069), 7, "cyan", 0.25, behind=0.07, name="Flame haze")
    t = (p+0.21) % 1
    smoke(k, (-0.29-0.08*t,-0.105,1.10+0.29*t), 0.30, 0.053, p, 0.32*sin(pi*t),
          "Rising pylon mist", angle=69)


def plant(k, i, n):
    p = i/n
    k.ground(lib.circle(0.20), reach_px=5, alpha=0.47)
    bowl = lib.lathe(((0,0.073),(0.112,0.073),(0.134,0.095),(0.21,0.191),
                      (0.207,0.211),(0.181,0.207),(0.145,0.129),(0,0.121)), n=38)
    k.crack(bowl, ("slate","gold_deep",0.26), "obsidian", "gold_deep", 0.28, scale=2.8,
            width=0.022, roughness=0.84, name="Cracked stone bowl")
    k.lit(lib.lathe(((0,0.083),(0.11,0.083),(0.104,0.032),(0,0.032)), n=24),
          "navy", roughness=0.81, name="Bowl foot")
    for j, (x,y,z) in enumerate(((-0.365,-0.094,0.67),(-0.177,0.16,0.73),
                                 (0.02,0.085,0.79),(0.24,0.11,0.61),(0.18,-0.23,0.49))):
        d = 0.025*wave(p-0.16*j)
        pts = ((0,0,0.16,0.019,0.014), (0.16*x,0.22*y,z*0.62,0.017,0.010),
               (0.49*x,0.57*y,z,0.014,0.008), (0.78*x+d*0.72,0.77*y,z*0.994,0.010,0.006),
               (x+d,y,z-0.112,0.002,0.002))
        k.lit(reed(pts), "leaf", roughness=0.68, name="Fern rachis")
        samples = lib.curve(pts, 24)
        for q, idx in enumerate(range(8, 24, 2)):
            a,b,c = samples[idx][:3]
            size = 0.077 * (1 - q/10)
            for side in (-1,1):
                dx = side * size * (0.31+abs(y)*2.1)
                dy = side * size * (0.50+abs(x)*1.5)
                leaf = ((a,b,c,0.005,0.004),(a+dx*0.56,b+dy*0.65,c+0.026,0.023,0.006),
                        (a+dx,b+dy,c-0.035,0.001,0.001))
                k.lit(reed(leaf, up=(0,0,1), section=6, samples=7, curl=0.6),
                      ("leaf","teal",(q % 3)*0.20), roughness=0.72, name="Fern pinna")
        if j < 4:
            opening = 1+0.19*wave(p-j*0.25)
            pos = (x+d,y,z-0.103)
            bell = lib.lathe(((0.047,-0.055),(0.041,-0.035),(0.029,-0.004),
                              (0.008,0.019),(0,-0.009),(0.016,-0.024),(0.039,-0.055)), n=20)
            bone(k, bell, pos, (12, -16 if j < 2 else 16, 0), (opening, opening, 1),
                 colour="ivory_shade", name="Pale flower bell")
            k.glow(lib.ball(12, 8), "cyan_core", (pos[0],pos[1]-0.019,pos[2]-0.047),
                   scale=(0.017,0.020,0.021), bright=0.69+0.18*wave(p-j/4), name="Flower heart")
    for j in range(8):
        t = (p+j/8) % 1
        k.holo(lib.ball(10,6), "cyan_core", 0.68*sin(pi*t), (0.27*cos(j*2.4)+0.04*wave(t),
               0.15*sin(j*2.4), 0.61-0.40*t), scale=0.009+0.005*(j%3), name="Falling spore")


def wall_segment(k, i, n):
    y = 0.5
    k.card(lib.halo_card(((-.48,y-.05),(.48,y-.05),(.48,y+.05),(-.48,y+.05)), 4*lib.PX),
           "void", 0.46, (0,0,0.002), name="Wall shadow")
    k.lit(lib.box(1, 0.11, 0.14, 0.012), ("slate","slate_light",0.27), (0,y,0.07),
          roughness=0.8, name="Stone plinth")
    for x in (-.5,.5):
        ctrl = ((x,y,.04,.055,.05),(x,y,.21,.048,.045),(x,y,.62,.034,.035),
                (x,y,.89,.032,.029),(x,y-.025,1.024,.028,.022),
                (x,y-.081,1.048,.019,.016),(x,y-.111,0.998,.004,.004))
        bone(k, reed(ctrl, up=(1,0,0), samples=26), name="Hooked bone post")
        k.lit(lib.torus(0.047,0.012,n=20), "gold_deep", (x,y,0.225), roughness=0.72,
              name="Post ferrule")
    def warp(x,t):
        top = 0.74 + 0.18*(x/.467)**2
        hem = 0.24 + 0.045*sin(x*53) + 0.022*cos(x*97)
        return (x, y-0.004+0.023*cos(x*51)*(0.4+0.6*t), top*(1-t)+hem*t)
    xs = [-.467 + .934*j/40 for j in range(41)]
    k.veil(sheet([[warp(x,t) for x in xs] for t in (0,.15,.3,.45,.6,.75,.9,1)]),
           "violet_cloth", 0.45, fade=(0.202,0.36), roughness=0.8, name="Sagging wall veil")
    ctrl = tuple((a,b-0.012,c,0.0038,0.0037) for a,b,c in (warp(x,.20) for x in xs[::2]))
    k.glow(reed(ctrl, samples=44, section=6), "cyan", bright=0.66, name="Teal stitch")


def fx_ambient(k, i, n):
    p = i/n
    drift = wave(p-0.12)
    pos = lib.RIGHT * (0.068*wave(p)) + lib.UP * (0.077*drift)
    smoke(k, pos, 0.48, 0.139, p,
          0.227 + 0.073*sin(pi*p)**2, "Uncurling ambient smoke", angle=13+29*wave(p+0.12))


BUILDERS = {fn.__name__: fn for fn in (tile_floor_a, tile_floor_b, tile_floor_glow,
            desk, desk_screen_on, nexus_core, pylon, plant, wall_segment, fx_ambient)}
