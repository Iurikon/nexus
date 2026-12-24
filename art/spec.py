"""Floor art contract: palette, projection, sprite table and groups.

Plain data plus the name lookup that every script shares. It is imported both by
Blender's Python and by the system Python, so it uses neither bpy nor Pillow.
"""
import math
import os

ART = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(ART)
RAW_DIR = os.path.join(ART, ".cache", "raw")
PREVIEW_DIR = os.path.join(ART, "preview")
BLEND_DIR = os.path.join(ART, "blend")
OUT_DIR = os.path.join(ROOT, "assets", "floor")
MANIFEST = os.path.join(OUT_DIR, "manifest.json")

PALETTE = {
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


SPRITES = {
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
TILES = [n for n in SPRITES if n.startswith("tile_")]

_STATE_TIMING = {"idle": (8, 6, True), "work": (8, 10, True), "talk": (8, 8, True),
                 "done": (8, 10, False), "error": (6, 6, True)}

GROUPS = {"environment": list(SPRITES), "agents_a": [], "agents_b": []}

for _n, _role in enumerate(ROLES):
    for _state in STATES:
        _name = f"agent_{_role}_{_state}"
        SPRITES[_name] = _sprite(128, 192, *_STATE_TIMING[_state], 64, 168)
        GROUPS["agents_a" if _n < 3 else "agents_b"].append(_name)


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
