"""Tal'darim theme data: palette, timing, extra sprites, lights and crystals.

Plain data only (no bpy, no Pillow). Spec: docs/design/themes.md sections 2, 3.2, 3.4, 6.
"""

PALETTE = {
    "void": "#0A0607",
    "obsidian": "#170C0E",
    "navy": "#2B1417",
    "slate": "#57262B",
    "slate_light": "#A44A4E",
    "gold_deep": "#86603F",
    "gold": "#DE9F5E",
    "gold_light": "#F6D9AE",
    "ivory": "#F0E4DE",
    "ivory_shade": "#C8BCC0",
    "teal": "#6E3A2E",
    "leaf": "#7A2A22",
    "violet": "#B565D8",
    "violet_cloth": "#5E2B52",
    "violet_light": "#E3BDF2",
    "cyan_deep": "#A81A2A",
    "cyan": "#FF3B4A",
    "cyan_core": "#FFD8CC",
    "success": "#7DF0A8",
    "error": "#FFD028",
}

TIMING = {
    "tile_floor_glow": (16, 10),
    "desk_screen_on": (16, 12),
    "nexus_core": (16, 10),
    "pylon": (12, 8),
    "plant": (12, 8),
    "agent_idle": (12, 8),
    "agent_work": (16, 14),
    "agent_talk": (12, 10),
    "agent_done": (12, 15),
    "agent_error": (10, 8),
}

EXTRA = {
    "fx_ambient": {
        "frame_w": 64,
        "frame_h": 64,
        "frames": 12,
        "fps": 8,
        "loop": True,
        "anchor": [32, 32],
    },
}

LIGHTS = {
    "key": ((45, 0, -18), 3.2, "#FFE6D6"),
    "rim": ((78, 0, 150), 2.8, "#FF5A46"),
    "world": (0.45, "#8A6A70"),
}

CRYSTALS = {
    "cyan": ("cyan_deep", "cyan", "cyan_core"),
    "violet": ("#632B78", "violet", "violet_light"),
    "wine": ("#3E1432", "#7E2E68", "violet_light"),
    "error": ("#A67A10", "error", "#FFF2A6"),
}

FLOOR_LUMA = (12, 40)
