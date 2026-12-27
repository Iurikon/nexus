"""Floor art contract: palette, projection, sprite table, groups and themes.

Plain data plus the name lookup that every script shares. It is imported both by
Blender's Python and by the system Python, so it uses neither bpy nor Pillow.
"""
import importlib
import math
import os
import sys

ART = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(ART)

THEMES = ("nexus", "nerazim", "taldarim")
THEME = "nexus"

DEFAULT_OUT_DIR = os.path.join(ROOT, "assets", "floor")
RAW_DIR = os.path.join(ART, ".cache", "raw")
PREVIEW_DIR = os.path.join(ART, "preview")
BLEND_DIR = os.path.join(ART, "blend")
OUT_DIR = DEFAULT_OUT_DIR
MANIFEST = os.path.join(OUT_DIR, "manifest.json")

_DEFAULT_PALETTE = {
    "void": "#070B18",
    "obsidian": "#0E1730",
    "navy": "#1B2A52",
    "slate": "#34509A",
    "slate_light": "#4A6BC4",
    "gold_deep": "#8A5A1E",
    "gold": "#E9B44C",
    "gold_light": "#FFE2A0",
    "ivory": "#E6ECF8",
    "ivory_shade": "#C9D4EE",
    "teal": "#2F8F95",
    "leaf": "#1FA58A",
    "violet": "#8B5CFF",
    "violet_cloth": "#7A5BD6",
    "violet_light": "#C9A8FF",
    "cyan_deep": "#1B8FC9",
    "cyan": "#35D6FF",
    "cyan_core": "#C8F6FF",
    "success": "#6BFFB0",
    "error": "#FF4D5E",
}

_DEFAULT_LIGHTS = {
    "key": ((45, 0, -18), 3.3, "#FFF1DC"),
    "rim": ((78, 0, 150), 2.2, "#9B7BFF"),
    "world": (0.55, "#8FA6E0"),
}

_DEFAULT_CRYSTALS = {
    "cyan": ("cyan_deep", "cyan", "cyan_core"),
    "violet": (("violet", "navy", 0.45), "violet", "violet_light"),
    "wine": (("violet", "void", 0.55), ("violet", "navy", 0.15), ("violet", "violet_light", 0.45)),
    "error": (("error", "navy", 0.45), "error", ("error", "ivory", 0.5)),
}

_DEFAULT_FLOOR_LUMA = (20, 48)
_DEFAULT_MAX_TRIANGLES = 60000
_DEFAULT_MAX_BYTES = 8 * 1024 * 1024

SCHEMA = 1
TILE_W, TILE_H = 128, 64
PPU = TILE_W / math.sqrt(2)     # pixels per world unit across the camera plane
SUPERSAMPLE = 4                 # raw frames are this many times the frame size
SAMPLES = 16

ROLES = ["designer", "tester", "implementer", "reviewer", "artist", "lead"]
STATES = ["idle", "work", "talk", "done", "error"]


def _sprite(w, h, frames, fps, loop, ax, ay):
    return {"frame_w": w, "frame_h": h, "frames": frames, "fps": fps,
            "loop": loop, "anchor": [ax, ay]}


def _copy_sprite(s):
    return {**s, "anchor": list(s["anchor"])}


_DEFAULT_ENV_SPRITES = {
    "tile_floor_a": _sprite(128, 64, 1, 1, True, 64, 32),
    "tile_floor_b": _sprite(128, 64, 1, 1, True, 64, 32),
    "tile_floor_glow": _sprite(128, 64, 8, 6, True, 64, 32),
    "desk": _sprite(224, 176, 1, 1, True, 112, 120),
    "desk_screen_on": _sprite(224, 176, 8, 8, True, 112, 120),
    "nexus_core": _sprite(320, 352, 8, 6, True, 160, 272),
    "pylon": _sprite(96, 176, 8, 6, True, 48, 144),
    "plant": _sprite(96, 128, 6, 5, True, 48, 100),
    "wall_segment": _sprite(160, 160, 1, 1, True, 80, 128),
}

_STATE_TIMING = {"idle": (8, 6, True), "work": (8, 10, True), "talk": (8, 8, True),
                 "done": (8, 10, False), "error": (6, 6, True)}

DEFAULT_SPRITES = {k: _copy_sprite(v) for k, v in _DEFAULT_ENV_SPRITES.items()}
for _role in ROLES:
    for _state in STATES:
        DEFAULT_SPRITES[f"agent_{_role}_{_state}"] = _sprite(
            128, 192, *_STATE_TIMING[_state], 64, 168)

_VALID_TIMING_KEYS = set(DEFAULT_SPRITES) | {f"agent_{s}" for s in STATES}

PALETTE = dict(_DEFAULT_PALETTE)
LIGHTS = dict(_DEFAULT_LIGHTS)
CRYSTALS = dict(_DEFAULT_CRYSTALS)
FLOOR_LUMA = _DEFAULT_FLOOR_LUMA
MAX_TRIANGLES = _DEFAULT_MAX_TRIANGLES
MAX_BYTES = _DEFAULT_MAX_BYTES
SPRITES = {}
TILES = []
GROUPS = {}


def _build_tables(timing=None, extra=None):
    timing = timing or {}
    extra = extra or {}
    for key in timing:
        if key not in _VALID_TIMING_KEYS:
            raise ValueError(f"TIMING: unknown key '{key}'")
    sprites = {}
    env_names = []
    for name, base in _DEFAULT_ENV_SPRITES.items():
        s = _copy_sprite(base)
        if name in timing:
            frames, fps = timing[name]
            s["frames"], s["fps"] = int(frames), int(fps)
        sprites[name] = s
        env_names.append(name)
    for name, entry in extra.items():
        if name in DEFAULT_SPRITES:
            raise ValueError(f"EXTRA: '{name}' collides with a default sprite")
        sprites[name] = _copy_sprite(entry)
        env_names.append(name)
    groups = {"environment": env_names, "agents_a": [], "agents_b": []}
    for n, role in enumerate(ROLES):
        for state in STATES:
            name = f"agent_{role}_{state}"
            s = _copy_sprite(DEFAULT_SPRITES[name])
            shorthand = f"agent_{state}"
            if shorthand in timing:
                frames, fps = timing[shorthand]
                s["frames"], s["fps"] = int(frames), int(fps)
            if name in timing:
                frames, fps = timing[name]
                s["frames"], s["fps"] = int(frames), int(fps)
            sprites[name] = s
            groups["agents_a" if n < 3 else "agents_b"].append(name)
    tiles = [n for n in sprites if n.startswith("tile_")]
    return sprites, tiles, groups


def use(theme_id):
    """Switch module globals to the named theme. ValueError if unknown."""
    global THEME, PALETTE, SPRITES, TILES, GROUPS
    global RAW_DIR, PREVIEW_DIR, BLEND_DIR, OUT_DIR, MANIFEST
    global LIGHTS, CRYSTALS, FLOOR_LUMA, MAX_TRIANGLES, MAX_BYTES

    if theme_id not in THEMES:
        raise ValueError(f"--theme: no theme called '{theme_id}'")

    if theme_id == "nexus":
        THEME = "nexus"
        PALETTE = dict(_DEFAULT_PALETTE)
        SPRITES, TILES, GROUPS = _build_tables()
        RAW_DIR = os.path.join(ART, ".cache", "raw")
        PREVIEW_DIR = os.path.join(ART, "preview")
        BLEND_DIR = os.path.join(ART, "blend")
        OUT_DIR = DEFAULT_OUT_DIR
        MANIFEST = os.path.join(OUT_DIR, "manifest.json")
        LIGHTS = dict(_DEFAULT_LIGHTS)
        CRYSTALS = dict(_DEFAULT_CRYSTALS)
        FLOOR_LUMA = _DEFAULT_FLOOR_LUMA
        MAX_TRIANGLES = _DEFAULT_MAX_TRIANGLES
        MAX_BYTES = _DEFAULT_MAX_BYTES
        return THEME

    if ART not in sys.path:
        sys.path.insert(0, ART)
    importlib.invalidate_caches()
    data = importlib.import_module(f"themes.{theme_id}.data")

    palette = dict(data.PALETTE)
    if set(palette) != set(_DEFAULT_PALETTE):
        missing = sorted(set(_DEFAULT_PALETTE) - set(palette))
        extra_keys = sorted(set(palette) - set(_DEFAULT_PALETTE))
        raise ValueError(f"PALETTE: key mismatch (missing={missing}, extra={extra_keys})")

    timing = getattr(data, "TIMING", {})
    extra = getattr(data, "EXTRA", {})
    sprites, tiles, groups = _build_tables(timing, extra)

    THEME = theme_id
    PALETTE = palette
    SPRITES = sprites
    TILES = tiles
    GROUPS = groups
    RAW_DIR = os.path.join(ART, ".cache", "raw", theme_id)
    PREVIEW_DIR = os.path.join(ART, "preview", theme_id)
    BLEND_DIR = os.path.join(ART, "blend", theme_id)
    OUT_DIR = os.path.join(ROOT, "assets", "themes", theme_id)
    MANIFEST = os.path.join(OUT_DIR, "manifest.json")
    LIGHTS = {**_DEFAULT_LIGHTS, **getattr(data, "LIGHTS", {})}
    CRYSTALS = {**_DEFAULT_CRYSTALS, **getattr(data, "CRYSTALS", {})}
    FLOOR_LUMA = tuple(getattr(data, "FLOOR_LUMA", _DEFAULT_FLOOR_LUMA))
    MAX_TRIANGLES = 120000
    MAX_BYTES = 12 * 1024 * 1024
    return THEME


use("nexus")


def select(only):
    """Sprite names for an --only value, in table order. ValueError if one is unknown."""
    if only is None:
        return list(SPRITES)
    chosen = set()
    for word in only.split(","):
        word = word.strip()
        if word in GROUPS:
            hits = GROUPS[word]
        else:
            hits = [n for n in SPRITES if n == word or (word and n.startswith(word + "_"))]
        if not hits:
            raise ValueError(f"--only: no sprite, group or prefix called '{word}'")
        chosen.update(hits)
    return [n for n in SPRITES if n in chosen]
