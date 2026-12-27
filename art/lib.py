"""Scene, camera, lights, materials and mesh helpers for the floor art (Blender).

Every frame of every sprite is built from scratch by a plain function of the frame
number. Meshes are shared by their arguments and materials by their name, so a
rebuild costs little and there is no animation state to get out of step.
"""
import math
from contextlib import contextmanager

import bmesh
import bpy
from mathutils import Euler, Matrix, Vector

import spec

TAU = math.tau
CAM_EULER = (math.radians(60), 0.0, math.radians(45))
CAM_ROT = Euler(CAM_EULER).to_matrix()
RIGHT, UP, BACK = (CAM_ROT.col[i].copy() for i in range(3))   # BACK points at the camera
CAM_DEG = (60, 0, 45)
KEY_DIR = Euler((math.radians(45), 0, math.radians(-18))).to_matrix() @ Vector((0, 0, 1))
PX = 1 / spec.PPU               # one final pixel in world units, across the camera plane


# --- colour ---------------------------------------------------------------------

def rgb(colour):
    """Linear RGB from a palette name, a hex string, or a (name, name, mix) triple."""
    if isinstance(colour, tuple):
        a, b, t = rgb(colour[0]), rgb(colour[1]), colour[2]
        return tuple(x + (y - x) * t for x, y in zip(a, b))
    h = spec.PALETTE.get(colour, colour)
    out = []
    for i in (1, 3, 5):
        c = int(h[i:i + 2], 16) / 255
        out.append(c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4)
    return tuple(out)


def _label(colour):
    if isinstance(colour, tuple):
        return f"{_label(colour[0])}_{_label(colour[1])}_{round(colour[2] * 100)}"
    return colour.lstrip("#")


# --- scene ----------------------------------------------------------------------

def setup_scene():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    _materials.clear()
    _meshes.clear()
    sc = bpy.context.scene
    r = sc.render
    r.engine = "BLENDER_EEVEE"
    r.film_transparent = True
    r.filter_size = 1.0
    r.resolution_percentage = 100
    r.image_settings.file_format = "PNG"
    r.image_settings.color_mode = "RGBA"
    r.image_settings.color_depth = "8"
    r.image_settings.compression = 5
    sc.display_settings.display_device = "sRGB"
    sc.view_settings.view_transform = "Standard"
    sc.view_settings.look = "None"
    sc.view_settings.exposure = 0
    sc.view_settings.gamma = 1
    sc.eevee.taa_render_samples = spec.SAMPLES
    sc.eevee.use_raytracing = False
    sc.eevee.use_fast_gi = False

    world = bpy.data.worlds.new("floor_world")
    sc.world = world
    world.use_nodes = True
    tree = world.node_tree
    tree.nodes.clear()
    bg = tree.nodes.new("ShaderNodeBackground")
    w_strength, w_colour = spec.LIGHTS["world"]
    bg.inputs["Color"].default_value = (*rgb(w_colour), 1)
    bg.inputs["Strength"].default_value = w_strength
    out = tree.nodes.new("ShaderNodeOutputWorld")
    tree.links.new(bg.outputs[0], out.inputs[0])

    rig = bpy.data.collections.new("floor_lights")
    sc.collection.children.link(rig)
    for name, key in (("floor_key", "key"), ("floor_rim", "rim")):
        rot, power, colour = spec.LIGHTS[key]
        lamp = bpy.data.lights.new(name, "SUN")
        lamp.energy = power
        lamp.color = rgb(colour)
        lamp.angle = 0.1
        ob = bpy.data.objects.new(name, lamp)
        ob.rotation_euler = [math.radians(a) for a in rot]
        rig.objects.link(ob)
    return sc


def make_camera(sprite, collection):
    s = spec.SPRITES[sprite]
    w, h = s["frame_w"], s["frame_h"]
    ax, ay = s["anchor"]
    data = bpy.data.cameras.new(f"cam_{sprite}")
    data.type = "ORTHO"
    data.sensor_fit = "HORIZONTAL"
    data.ortho_scale = w / spec.PPU
    data.clip_end = 60
    cam = bpy.data.objects.new(f"cam_{sprite}", data)
    cam.rotation_euler = CAM_EULER
    cam.location = CAM_ROT @ Vector(((w / 2 - ax) / spec.PPU, (ay - h / 2) / spec.PPU, 20))
    collection.objects.link(cam)
    return cam


# --- materials ------------------------------------------------------------------

_materials = {}


def _key_dir():
    rot = spec.LIGHTS["key"][0]
    return Euler([math.radians(a) for a in rot]).to_matrix() @ Vector((0, 0, 1))


def _new_tree(name):
    mat = bpy.data.materials.new(name)
    mat.use_nodes = True
    mat.node_tree.nodes.clear()
    out = mat.node_tree.nodes.new("ShaderNodeOutputMaterial")
    return mat, mat.node_tree, out


def _lit(name, colour, metallic, roughness, specular):
    mat, tree, out = _new_tree(name)
    b = tree.nodes.new("ShaderNodeBsdfPrincipled")
    b.inputs["Base Color"].default_value = (*rgb(colour), 1)
    b.inputs["Metallic"].default_value = metallic
    b.inputs["Roughness"].default_value = roughness
    b.inputs["Specular IOR Level"].default_value = specular
    tree.links.new(b.outputs[0], out.inputs[0])
    mat.diffuse_color = (*rgb(colour), 1)
    return mat


def _veil(name, colour, fade, roughness, specular):
    """Lit cloth or smoke mixed with Transparent; object alpha sets opacity."""
    mat, tree, out = _new_tree(name)
    n, link = tree.nodes, tree.links
    b = n.new("ShaderNodeBsdfPrincipled")
    b.inputs["Base Color"].default_value = (*rgb(colour), 1)
    b.inputs["Metallic"].default_value = 0.0
    b.inputs["Roughness"].default_value = roughness
    b.inputs["Specular IOR Level"].default_value = specular
    clear = n.new("ShaderNodeBsdfTransparent")
    info = n.new("ShaderNodeObjectInfo")
    fac = info.outputs["Alpha"]
    if fade is not None:
        z0, z1 = fade
        geo = n.new("ShaderNodeNewGeometry")
        sep = n.new("ShaderNodeSeparateXYZ")
        link.new(geo.outputs["Position"], sep.inputs[0])
        span = n.new("ShaderNodeMapRange")
        span.clamp = True
        span.inputs["From Min"].default_value = z0
        span.inputs["From Max"].default_value = z1
        span.inputs["To Min"].default_value = 0.0
        span.inputs["To Max"].default_value = 1.0
        link.new(sep.outputs["Z"], span.inputs["Value"])
        mul = n.new("ShaderNodeMath")
        mul.operation = "MULTIPLY"
        link.new(fac, mul.inputs[0])
        link.new(span.outputs["Result"], mul.inputs[1])
        fac = mul.outputs[0]
    mix = n.new("ShaderNodeMixShader")
    link.new(fac, mix.inputs[0])
    link.new(clear.outputs[0], mix.inputs[1])
    link.new(b.outputs[0], mix.inputs[2])
    link.new(mix.outputs[0], out.inputs[0])
    mat.surface_render_method = "BLENDED"
    mat.diffuse_color = (*rgb(colour), 1)
    return mat


def _crack(name, base, hot, core, scale, width, metallic, roughness, specular):
    """Dark surface with procedural Voronoi cracks; object alpha sets heat (0..1)."""
    mat, tree, out = _new_tree(name)
    n, link = tree.nodes, tree.links
    b = n.new("ShaderNodeBsdfPrincipled")
    b.inputs["Base Color"].default_value = (*rgb(base), 1)
    b.inputs["Metallic"].default_value = metallic
    b.inputs["Roughness"].default_value = roughness
    b.inputs["Specular IOR Level"].default_value = specular

    tc = n.new("ShaderNodeTexCoord")
    vor = n.new("ShaderNodeTexVoronoi")
    vor.feature = "DISTANCE_TO_EDGE"
    vor.inputs["Scale"].default_value = scale
    link.new(tc.outputs["Object"], vor.inputs["Vector"])

    edge = n.new("ShaderNodeMapRange")
    edge.interpolation_type = "SMOOTHSTEP"
    edge.clamp = True
    edge.inputs["From Min"].default_value = 0.0
    edge.inputs["From Max"].default_value = max(width, 1e-4)
    edge.inputs["To Min"].default_value = 1.0
    edge.inputs["To Max"].default_value = 0.0
    link.new(vor.outputs["Distance"], edge.inputs["Value"])

    mid = n.new("ShaderNodeMapRange")
    mid.interpolation_type = "SMOOTHSTEP"
    mid.clamp = True
    mid.inputs["From Min"].default_value = 0.0
    mid.inputs["From Max"].default_value = max(width * 0.4, 1e-4)
    mid.inputs["To Min"].default_value = 1.0
    mid.inputs["To Max"].default_value = 0.0
    link.new(vor.outputs["Distance"], mid.inputs["Value"])

    col = n.new("ShaderNodeMix")
    col.data_type = "RGBA"
    col.inputs["A"].default_value = (*rgb(hot), 1)
    col.inputs["B"].default_value = (*rgb(core), 1)
    link.new(mid.outputs["Result"], col.inputs["Factor"])

    em = n.new("ShaderNodeEmission")
    em.inputs["Strength"].default_value = 1.0
    link.new(col.outputs["Result"], em.inputs["Color"])

    info = n.new("ShaderNodeObjectInfo")
    mul = n.new("ShaderNodeMath")
    mul.operation = "MULTIPLY"
    mul.use_clamp = True
    link.new(edge.outputs["Result"], mul.inputs[0])
    link.new(info.outputs["Alpha"], mul.inputs[1])

    mix = n.new("ShaderNodeMixShader")
    link.new(mul.outputs[0], mix.inputs[0])
    link.new(b.outputs[0], mix.inputs[1])
    link.new(em.outputs[0], mix.inputs[2])
    link.new(mix.outputs[0], out.inputs[0])
    mat.diffuse_color = (*rgb(base), 1)
    return mat


def _crystal(name, kind):
    """Emission whose colour follows the facet normal, times the object colour."""
    mat, tree, out = _new_tree(name)
    n, link = tree.nodes, tree.links
    geo = n.new("ShaderNodeNewGeometry")
    dot = n.new("ShaderNodeVectorMath")
    dot.operation = "DOT_PRODUCT"
    dot.inputs[1].default_value = _key_dir()
    link.new(geo.outputs["True Normal"], dot.inputs[0])
    span = n.new("ShaderNodeMapRange")
    span.inputs["From Min"].default_value = -0.75
    span.inputs["From Max"].default_value = 1.0
    link.new(dot.outputs["Value"], span.inputs["Value"])
    ramp = n.new("ShaderNodeValToRGB")
    e = ramp.color_ramp.elements
    lo, mid, hi = spec.CRYSTALS[kind]
    e[0].position, e[0].color = 0.12, (*rgb(lo), 1)
    e[1].position, e[1].color = 0.95, (*rgb(hi), 1)
    m = e.new(0.6)
    m.color = (*rgb(mid), 1)
    link.new(span.outputs[0], ramp.inputs[0])
    info = n.new("ShaderNodeObjectInfo")
    mul = n.new("ShaderNodeVectorMath")
    mul.operation = "MULTIPLY"
    link.new(ramp.outputs[0], mul.inputs[0])
    link.new(info.outputs["Color"], mul.inputs[1])
    em = n.new("ShaderNodeEmission")
    link.new(mul.outputs[0], em.inputs["Color"])
    link.new(em.outputs[0], out.inputs[0])
    return mat


def _glow(name, blended, vertex):
    """Flat emission in the object colour. Blended: object alpha is the opacity.
    Vertex: colour and opacity are also multiplied by the attribute 'tint'."""
    mat, tree, out = _new_tree(name)
    n, link = tree.nodes, tree.links
    info = n.new("ShaderNodeObjectInfo")
    em = n.new("ShaderNodeEmission")
    colour, alpha = info.outputs["Color"], info.outputs["Alpha"]
    if vertex:
        att = n.new("ShaderNodeAttribute")
        att.attribute_name = "tint"
        mul = n.new("ShaderNodeVectorMath")
        mul.operation = "MULTIPLY"
        link.new(colour, mul.inputs[0])
        link.new(att.outputs["Color"], mul.inputs[1])
        times = n.new("ShaderNodeMath")
        times.operation = "MULTIPLY"
        link.new(alpha, times.inputs[0])
        link.new(att.outputs["Alpha"], times.inputs[1])
        colour, alpha = mul.outputs[0], times.outputs[0]
    link.new(colour, em.inputs["Color"])
    if not blended:
        link.new(em.outputs[0], out.inputs[0])
        return mat
    clear = n.new("ShaderNodeBsdfTransparent")
    mix = n.new("ShaderNodeMixShader")
    link.new(alpha, mix.inputs[0])
    link.new(clear.outputs[0], mix.inputs[1])
    link.new(em.outputs[0], mix.inputs[2])
    link.new(mix.outputs[0], out.inputs[0])
    mat.surface_render_method = "BLENDED"
    return mat


def material(prefix, kind, colour=None, **kw):
    suffix = f"_{_label(colour)}" if colour else ""
    if kw:
        parts = []
        for k, v in sorted(kw.items()):
            if isinstance(v, float):
                parts.append(f"{k}{round(v * 1000)}")
            elif isinstance(v, tuple):
                parts.append(f"{k}_{'_'.join(str(round(x * 1000)) if isinstance(x, float) else _label(x) if isinstance(x, str) else str(x) for x in v)}")
            elif isinstance(v, str):
                parts.append(f"{k}_{_label(v)}")
            else:
                parts.append(f"{k}_{v}")
        suffix += "_" + "_".join(parts)
    name = f"{prefix}_{kind}{suffix}"
    if name not in _materials:
        if kind == "matte":
            mat = _lit(name, colour, 0, 0.5, 0.3)
        elif kind == "floor":
            mat = _lit(name, colour, 0, 0.5, 0)
        elif kind == "metal":
            mat = _lit(name, colour, 0.15, 0.45, 0.3)
        elif kind == "lit":
            mat = _lit(name, colour, kw.get("metallic", 0.0), kw.get("roughness", 0.5),
                       kw.get("specular", 0.3))
        elif kind == "veil":
            mat = _veil(name, colour, kw.get("fade"), kw.get("roughness", 0.5),
                        kw.get("specular", 0.3))
        elif kind == "crack":
            mat = _crack(name, colour, kw["hot"], kw["core"], kw.get("scale", 6.0),
                         kw.get("width", 0.04), kw.get("metallic", 0.0),
                         kw.get("roughness", 0.5), kw.get("specular", 0.3))
        elif kind == "crystal":
            mat = _crystal(name, colour)
        elif kind == "glow":
            mat = _glow(name, False, False)
        elif kind == "holo":
            mat = _glow(name, True, False)
        elif kind == "card":
            mat = _glow(name, True, True)
        else:
            raise ValueError(kind)
        _materials[name] = mat
    return _materials[name]


# --- meshes ---------------------------------------------------------------------

_meshes = {}


def cached(key, make):
    """Return a cached mesh by key, calling make() once if absent."""
    if key not in _meshes:
        _meshes[key] = make()
    return _meshes[key]


def _cached(fn):
    def wrapper(*args, **kw):
        key = (fn.__name__, args, tuple(sorted(kw.items())))
        return cached(key, lambda: fn(*args, **kw))
    return wrapper


def _finish(bm, smooth=None, weld=True, fix_normals=True):
    if weld:
        bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=0.0004)
    if fix_normals:
        bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    me = bpy.data.meshes.new("shape")
    bm.to_mesh(me)
    bm.free()
    me.materials.append(None)
    if smooth is None:
        me.shade_flat()
    else:
        me.shade_smooth()
        me.set_sharp_from_angle(angle=math.radians(smooth))
    return me


def _from(verts, faces, smooth=None, **kw):
    bm = bmesh.new()
    vs = [bm.verts.new(v) for v in verts]
    for f in faces:
        if len(set(f)) >= 3:
            bm.faces.new([vs[i] for i in f])
    return _finish(bm, smooth, **kw)


def purge():
    """Drop meshes that no object uses any more."""
    drop = [k for k, me in _meshes.items() if me.users == 0]
    removed = set()
    for key in drop:
        me = _meshes.pop(key)
        if id(me) not in removed:
            removed.add(id(me))
            bpy.data.meshes.remove(me)


def curve(ctrl, n):
    """Catmull-Rom through control points of any dimension."""
    pts = [tuple(2 * a - b for a, b in zip(ctrl[0], ctrl[1])), *ctrl,
           tuple(2 * a - b for a, b in zip(ctrl[-1], ctrl[-2]))]
    out = []
    for i in range(n + 1):
        u = i / n * (len(ctrl) - 1)
        s = min(int(u), len(ctrl) - 2)
        t = u - s
        p0, p1, p2, p3 = pts[s:s + 4]
        out.append(tuple(
            0.5 * (2 * b + (c - a) * t + (2 * a - 5 * b + 4 * c - d) * t * t
                   + (3 * b - a - 3 * c + d) * t ** 3)
            for a, b, c, d in zip(p0, p1, p2, p3)))
    return out


@_cached
def ball(seg=28, rings=16):
    bm = bmesh.new()
    bmesh.ops.create_uvsphere(bm, u_segments=seg, v_segments=rings, radius=1)
    return _finish(bm, 60)


@_cached
def box(x, y, z, bevel=0.012, seg=2):
    bm = bmesh.new()
    bmesh.ops.create_cube(bm, size=1)
    for v in bm.verts:
        v.co = Vector((v.co.x * x, v.co.y * y, v.co.z * z))
    if bevel:
        bmesh.ops.bevel(bm, geom=bm.edges[:], offset=bevel, segments=seg, profile=0.5,
                        affect="EDGES", clamp_overlap=True)
    return _finish(bm)


@_cached
def prism(outline, z0, z1, bevel=0.012, seg=2, smooth=None):
    """Closed 2D outline raised from z0 to z1, with all rims bevelled."""
    bm = bmesh.new()
    low = [bm.verts.new((x, y, z0)) for x, y in outline]
    high = [bm.verts.new((x, y, z1)) for x, y in outline]
    bm.faces.new(low[::-1])
    bm.faces.new(high)
    rims = []
    for i in range(len(outline)):
        j = (i + 1) % len(outline)
        bm.faces.new((low[i], low[j], high[j], high[i]))
        rims += [bm.edges.get((low[i], low[j])), bm.edges.get((high[i], high[j]))]
    if bevel:
        bmesh.ops.bevel(bm, geom=rims, offset=bevel, segments=seg, profile=0.5,
                        affect="EDGES", clamp_overlap=True)
    return _finish(bm, smooth)


@_cached
def lathe(profile, n=40, smooth=35, arc=(0, 360)):
    """Profile of (radius, z), from bottom to top, turned about Z."""
    full = arc[1] - arc[0] >= 360
    cols = n if full else n + 1
    verts, faces = [], []
    for r, z in profile:
        for i in range(cols):
            a = math.radians(arc[0] + (arc[1] - arc[0]) * i / n)
            verts.append((r * math.cos(a), r * math.sin(a), z))
    for k in range(len(profile) - 1):
        for i in range(n):
            j = (i + 1) % cols
            a, b = k * cols, (k + 1) * cols
            faces.append((a + i, a + j, b + j, b + i))
    bm = bmesh.new()
    vs = [bm.verts.new(v) for v in verts]
    for f in faces:
        bm.faces.new([vs[i] for i in f])
    bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=0.0004)
    return _finish(bm, smooth)


@_cached
def gem(rings, n=6):
    """Flat facets through rings of (radius, z, half_step). Rings whose half_step
    differs are joined by triangles, which gives the cut-stone look."""
    bm = bmesh.new()
    loops = []
    for r, z, off in rings:
        if r == 0:
            loops.append(([bm.verts.new((0, 0, z))], off))
        else:
            loops.append(([bm.verts.new((r * math.cos(TAU * (i + off / 2) / n),
                                         r * math.sin(TAU * (i + off / 2) / n), z))
                           for i in range(n)], off))
    for (a, oa), (b, ob) in zip(loops, loops[1:]):
        for i in range(n):
            j = (i + 1) % n
            if len(a) == 1:
                bm.faces.new((a[0], b[j], b[i]))
            elif len(b) == 1:
                bm.faces.new((a[i], a[j], b[0]))
            elif oa == ob:
                bm.faces.new((a[i], a[j], b[j], b[i]))
            elif oa < ob:
                bm.faces.new((a[i], a[j], b[i]))
                bm.faces.new((a[j], b[j], b[i]))
            else:
                bm.faces.new((a[i], a[j], b[j]))
                bm.faces.new((a[i], b[j], b[i]))
    for loop in (loops[0][0], loops[-1][0]):
        if len(loop) > 1:
            bm.faces.new(loop)
    return _finish(bm)


@_cached
def sweep(ctrl, n=20, sec=12, up=(0, 0, 1), shape="round", curl=0.0, smooth=50):
    """Loft along control points (x, y, z, half_width, half_thickness).

    'up' is roughly the direction of the thickness. 'curl' bends both edges of the
    section away from it, which makes a crescent. 'blade' has sharp edges."""
    pts = curve(ctrl, n)
    if shape == "blade":
        section = [(1, 0), (0, 1), (-1, 0), (0, -1)]
        smooth = None
    else:
        section = [(math.cos(TAU * i / sec), math.sin(TAU * i / sec)) for i in range(sec)]
    hint = Vector(up)
    bm = bmesh.new()
    rings = []
    for i, p in enumerate(pts):
        a, b = pts[max(i - 1, 0)], pts[min(i + 1, n)]
        t = (Vector(b[:3]) - Vector(a[:3])).normalized()
        nor = (hint - t * hint.dot(t)).normalized()
        side = t.cross(nor)
        w, th = max(p[3], 0.0), max(p[4], 0.0)
        rings.append([bm.verts.new(Vector(p[:3]) + side * (w * c)
                                   + nor * (th * s - curl * w * c * c)) for c, s in section])
    m = len(section)
    for a, b in zip(rings, rings[1:]):
        for i in range(m):
            j = (i + 1) % m
            bm.faces.new((a[i], a[j], b[j], b[i]))
    bm.faces.new(rings[0][::-1])
    bm.faces.new(rings[-1])
    return _finish(bm, smooth)


@_cached
def torus(radius, minor, n=48, sec=10, squash=1.0):
    bm = bmesh.new()
    rings = []
    for i in range(n):
        a = TAU * i / n
        ring = []
        for k in range(sec):
            b = TAU * k / sec
            r = radius + minor * math.cos(b)
            ring.append(bm.verts.new((r * math.cos(a), r * math.sin(a),
                                      minor * squash * math.sin(b))))
        rings.append(ring)
    for i in range(n):
        a, b = rings[i], rings[(i + 1) % n]
        for k in range(sec):
            m = (k + 1) % sec
            bm.faces.new((a[k], b[k], b[m], a[m]))
    return _finish(bm, 80)


@_cached
def arc_band(r0, r1, a0, a1, height=0.0, n=16):
    """Flat ring sector from r0 to r1; degrees; a plate if it has a height."""
    pts = ([(r1 * math.cos(math.radians(a0 + (a1 - a0) * i / n)),
             r1 * math.sin(math.radians(a0 + (a1 - a0) * i / n))) for i in range(n + 1)]
           + [(r0 * math.cos(math.radians(a1 + (a0 - a1) * i / n)),
               r0 * math.sin(math.radians(a1 + (a0 - a1) * i / n))) for i in range(n + 1)])
    if height:
        bm = bmesh.new()
        m = len(pts)
        low = [bm.verts.new((x, y, 0)) for x, y in pts]
        high = [bm.verts.new((x, y, height)) for x, y in pts]
        for i in range(m):
            j = (i + 1) % m
            bm.faces.new((low[i], low[j], high[j], high[i]))
        for vs in (low, high):
            for i in range(n):
                bm.faces.new((vs[i], vs[i + 1], vs[m - 2 - i], vs[m - 1 - i]))
        return _finish(bm)
    m = len(pts)
    return _from([(x, y, 0) for x, y in pts],
                 [(i, i + 1, m - 2 - i, m - 1 - i) for i in range(n)], fix_normals=False)


@_cached
def flat(outline):
    """Flat polygon in the local XY plane."""
    return _from([(x, y, 0) for x, y in outline], [tuple(range(len(outline)))],
                 fix_normals=False)


@_cached
def stroke(points, width, taper=False):
    """Flat line in the local XY plane, with mitred corners and square ends."""
    pts = [Vector(p) for p in points]
    half = width / 2
    left, right = [], []
    for i, p in enumerate(pts):
        a = (p - pts[i - 1]).normalized() if i else None
        b = (pts[i + 1] - p).normalized() if i < len(pts) - 1 else None
        d = ((a or b) + (b or a)).normalized()
        nor = Vector((-d.y, d.x))
        k = half / max(0.35, nor.dot(Vector((-(b or a).y, (b or a).x))))
        if taper:
            k *= math.sin(math.pi * (0.12 + 0.76 * i / (len(pts) - 1)))
        left.append(p + nor * k)
        right.append(p - nor * k)
    verts = [(v.x, v.y, 0) for v in left + right]
    m = len(pts)
    return _from(verts, [(i, i + 1, m + i + 1, m + i) for i in range(m - 1)],
                 fix_normals=False, weld=False)


def _tinted(verts, faces, tints):
    me = bpy.data.meshes.new("card")
    me.from_pydata(verts, [], faces)
    att = me.attributes.new("tint", "FLOAT_COLOR", "POINT")
    att.data.foreach_set("color", [c for t in tints for c in t])
    me.materials.append(None)
    return me


@_cached
def halo_card(outline, reach, rings=7, dirs=56):
    """Convex outline, opaque inside, fading smoothly to nothing over 'reach'."""
    verts, tints, faces = [], [], []
    cx = sum(p[0] for p in outline) / len(outline)
    cy = sum(p[1] for p in outline) / len(outline)
    verts.append((cx, cy, 0))
    tints.append((1, 1, 1, 1))
    for k in range(rings + 1):
        t = k / rings
        for i in range(dirs):
            c, s = math.cos(TAU * i / dirs), math.sin(TAU * i / dirs)
            p = max(outline, key=lambda q: q[0] * c + q[1] * s)
            verts.append((p[0] + c * reach * t, p[1] + s * reach * t, 0))
            tints.append((1, 1, 1, (1 - t) ** 2 * (1 + 2 * t) * (1 - 0.4 * t)))
    for i in range(dirs):
        j = (i + 1) % dirs
        faces.append((0, 1 + i, 1 + j))
        for k in range(rings):
            a, b = 1 + k * dirs, 1 + (k + 1) * dirs
            faces.append((a + i, b + i, b + j, a + j))
    return _tinted(verts, faces, tints)


@_cached
def tint_grid(rows):
    """Sheet through rows of (x, y, z, r, g, b, a) points."""
    m = len(rows[0])
    verts = [p[:3] for row in rows for p in row]
    tints = [p[3:] for row in rows for p in row]
    faces = [(k * m + i, k * m + i + 1, (k + 1) * m + i + 1, (k + 1) * m + i)
             for k in range(len(rows) - 1) for i in range(m - 1)]
    return _tinted(verts, faces, tints)


# --- 2D outlines ----------------------------------------------------------------

def circle(r, n=32, ry=None):
    return tuple((r * math.cos(TAU * i / n), (ry or r) * math.sin(TAU * i / n))
                 for i in range(n))


def rounded(w, h, r, n=5):
    out = []
    for cx, cy, a0 in ((w / 2 - r, h / 2 - r, 0), (-w / 2 + r, h / 2 - r, 90),
                       (-w / 2 + r, -h / 2 + r, 180), (w / 2 - r, -h / 2 + r, 270)):
        for i in range(n + 1):
            a = math.radians(a0 + 90 * i / n)
            out.append((cx + r * math.cos(a), cy + r * math.sin(a)))
    return tuple(out)


def crescent(r, thick, span, n=18):
    """Outline of a crescent on a circle about the origin, bulging to +X, with its
    greatest thickness in the middle and points at +-span degrees."""
    outer, inner = [], []
    for i in range(n + 1):
        u = -1 + 2 * i / n
        a = math.radians(span * u)
        t = thick * (1 - u * u)
        outer.append(((r + t / 2) * math.cos(a), (r + t / 2) * math.sin(a)))
        if 0 < i < n:
            inner.append(((r - t / 2) * math.cos(a), (r - t / 2) * math.sin(a)))
    return tuple(outer + inner[::-1])


# --- building one sprite --------------------------------------------------------

class Kit:
    """Adds parts to one sprite's collection, under a stack of transforms."""

    def __init__(self, sprite, collection, prefix=None):
        self.sprite = sprite
        self.name = sprite
        self.prefix = prefix or sprite
        self.role = sprite.split("_")[1] if sprite.startswith("agent_") else None
        self.collection = collection
        self.objects = []
        self._stack = [Matrix()]

    def reset(self):
        if self.objects:
            bpy.data.batch_remove(self.objects)
        self.objects = []

    @contextmanager
    def at(self, loc=(0, 0, 0), rot=(0, 0, 0), scale=1.0, pivot=None):
        """Nested transform; degrees; uniform scale only, to keep children free of shear."""
        m = Matrix.LocRotScale(Vector(loc), Euler([math.radians(a) for a in rot]),
                               Vector((scale,) * 3))
        if pivot:
            p = Matrix.Translation(Vector(pivot))
            m = p @ m @ p.inverted()
        self._stack.append(self._stack[-1] @ m)
        try:
            yield self
        finally:
            self._stack.pop()

    def point(self, p):
        return self._stack[-1] @ Vector(p)

    def add(self, mesh, mat, loc=(0, 0, 0), rot=(0, 0, 0), scale=1.0, tint=None,
            name="part", shadow=True):
        ob = bpy.data.objects.new(f"{self.prefix}_{name}", mesh)
        s = (scale,) * 3 if isinstance(scale, (int, float)) else scale
        ob.matrix_world = self._stack[-1] @ Matrix.LocRotScale(
            Vector(loc), Euler([math.radians(a) for a in rot]), Vector(s))
        slot = ob.material_slots[0]
        slot.link = "OBJECT"
        slot.material = mat
        if tint:
            ob.color = tint
        if not shadow:
            ob.visible_shadow = False
        self.collection.objects.link(ob)
        self.objects.append(ob)
        return ob

    # one method per material, so call sites read as a parts list

    def matte(self, mesh, colour, *a, **kw):
        return self.add(mesh, material(self.prefix, "matte", colour), *a, **kw)

    def floor(self, mesh, colour, *a, **kw):
        return self.add(mesh, material(self.prefix, "floor", colour), *a, **kw)

    def gold(self, mesh, *a, colour="gold", **kw):
        return self.add(mesh, material(self.prefix, "metal", colour), *a, **kw)

    def lit(self, mesh, colour, *a, metallic=0.0, roughness=0.5, specular=0.3, **kw):
        return self.add(mesh, material(self.prefix, "lit", colour,
                                       metallic=metallic, roughness=roughness,
                                       specular=specular), *a, **kw)

    def veil(self, mesh, colour, alpha, *a, fade=None, roughness=0.5, specular=0.3, **kw):
        kw.setdefault("shadow", False)
        return self.add(mesh, material(self.prefix, "veil", colour,
                                       fade=fade, roughness=roughness,
                                       specular=specular), *a,
                        tint=(1, 1, 1, alpha), **kw)

    def crack(self, mesh, base, hot, core, heat, *a, scale=6.0, width=0.04,
              metallic=0.0, roughness=0.5, specular=0.3, **kw):
        return self.add(mesh, material(self.prefix, "crack", base,
                                       hot=hot, core=core, scale=scale, width=width,
                                       metallic=metallic, roughness=roughness,
                                       specular=specular), *a,
                        tint=(1, 1, 1, max(0.0, min(1.0, float(heat)))), **kw)

    def crystal(self, mesh, kind, *a, bright=1.0, **kw):
        kw.setdefault("shadow", False)
        return self.add(mesh, material(self.prefix, "crystal", kind), *a,
                        tint=(bright, bright, bright, 1), **kw)

    def glow(self, mesh, colour, *a, bright=1.0, **kw):
        kw.setdefault("shadow", False)
        return self.add(mesh, material(self.prefix, "glow"), *a,
                        tint=(*(c * bright for c in rgb(colour)), 1), **kw)

    def holo(self, mesh, colour, alpha, *a, bright=1.0, **kw):
        kw.setdefault("shadow", False)
        return self.add(mesh, material(self.prefix, "holo"), *a,
                        tint=(*(c * bright for c in rgb(colour)), alpha), **kw)

    def card(self, mesh, colour, alpha, *a, **kw):
        kw.setdefault("shadow", False)
        return self.add(mesh, material(self.prefix, "card"), *a,
                        tint=(*rgb(colour), alpha), **kw)

    def halo(self, centre, outline, reach_px, colour, alpha, behind=0.0, name="halo"):
        """Camera-facing glow about a point of the current space. The outline is in
        world units on the camera plane."""
        p = self.point(centre) - BACK * behind
        self._stack.append(Matrix())
        try:
            return self.card(halo_card(outline, reach_px * PX), colour, alpha, p, CAM_DEG,
                             name=name)
        finally:
            self._stack.pop()

    def ground(self, outline, reach_px=4, alpha=0.45, hover=None, hover_alpha=0.35,
               loc=(0, 0)):
        """Shadow card, and the light of a hovering object, on the floor."""
        r = reach_px * PX
        self.card(halo_card(outline, r), "void", alpha, (*loc, 0.002), name="shadow")
        if hover:
            self.card(halo_card(hover, 0.22), "cyan", hover_alpha, (*loc, 0.004),
                      name="hover_light")


def wave(i, n, shift=0.0, cycles=1):
    """Sine of a looping phase; shift in frames."""
    return math.sin(TAU * cycles * (i - shift) / n)


def triangles(objects):
    deps = bpy.context.evaluated_depsgraph_get()
    total = 0
    for ob in objects:
        me = ob.evaluated_get(deps).data
        me.calc_loop_triangles()
        total += len(me.loop_triangles)
    return total
