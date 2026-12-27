"""Mesh and motion vocabulary for the bone, cloth and smoke parts."""
from math import cos, radians, sin, tau

import lib


def wave(p):
    return sin(tau * p)


def ease(t):
    t = min(1.0, max(0.0, t))
    return t * t * (3 - 2 * t)


def arc(r, start, end, samples=24, ry=None):
    ry = r if ry is None else ry
    angles = [radians(start + (end - start) * i / samples) for i in range(samples + 1)]
    return tuple((r * cos(a), ry * sin(a)) for a in angles)


def bone(k, mesh, *pose, colour="gold", **kw):
    return k.lit(mesh, colour, *pose, metallic=0.1, roughness=0.65, **kw)


def cloth(k, mesh, colour, *pose, alpha=1, **kw):
    if alpha < 0.999:
        return k.veil(mesh, colour, alpha, *pose, roughness=0.8, **kw)
    return k.lit(mesh, colour, *pose, roughness=0.8, **kw)


def oval(k, colour, pos, size, *, rot=(0, 0, 0), name, **kw):
    return k.lit(lib.ball(24, 12), colour, pos, rot, size, name=name, **kw)


def reed(points, *, up=(0, 1, 0), section=8, samples=20, curl=0):
    return lib.sweep(tuple(points), samples, section, up=up, curl=curl)


def moon(r, width, span, depth):
    outline = lib.crescent(r, width, span, n=28)
    return lib.prism(outline, -depth / 2, depth / 2, min(depth / 4, 0.008), 1)


def sheet(rows):
    """Grid of explicit XYZ positions, suitable for sculpted cloth."""
    w = len(rows[0])
    return lib._from(
        [v for row in rows for v in row],
        [(a, a + 1, a + 1 + w, a + w)
         for a in range((len(rows)-1) * w) if a % w != w - 1],
        smooth=180, fix_normals=False,
    )


def smoke(k, pos, length, width, p, opacity, name, *, angle=0, horizontal=False):
    """A tapered curl with feathered edges and a violet-to-teal gradient."""
    rows = []
    start, end = lib.rgb("violet_light"), lib.rgb("cyan_deep")
    for j in range(25):
        t = j / 24
        x = length * (t - 0.5)
        y = width * (0.54 * sin(tau * (0.78 * t + 0.10 * wave(p))) + 0.45 * (t - 0.5))
        tint = tuple(a + (b - a) * t for a, b in zip(start, end))
        taper = sin(tau * t / 2) ** 0.65
        rows.append(tuple((x, y + width * taper * s, 0, *tint, taper * (1 - s * s) ** 2)
                          for s in (-1, -0.75, -0.48, 0, 0.48, 0.75, 1)))
    mesh = lib.tint_grid(tuple(rows))
    if horizontal:
        k.card(mesh, "#FFFFFF", opacity, pos, (0, 0, angle), name=name)
    else:
        centre = k.point(pos)
        # Match Kit.halo's world-space placement while keeping the curled mesh.
        k._stack.append(k._stack[0])
        try:
            with k.at(centre, lib.CAM_DEG):
                k.card(mesh, "#FFFFFF", opacity, rot=(0, 0, angle), name=name)
        finally:
            k._stack.pop()
