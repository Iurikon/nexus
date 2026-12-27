"""Nerazim palette, lighting and sprite timing."""

PALETTE = {
    "void": "#07060D", "obsidian": "#120F1E", "navy": "#221C38",
    "slate": "#443A66", "slate_light": "#6F609C",
    "gold_deep": "#776F5C", "gold": "#DCC088", "gold_light": "#F4EACB",
    "ivory": "#E4E1EC", "ivory_shade": "#B9B2CE", "teal": "#3C5F66",
    "leaf": "#4B7F6C", "violet": "#9A7BE0", "violet_cloth": "#5B4688",
    "violet_light": "#CBB8F2", "cyan_deep": "#14806F", "cyan": "#2FE0B8",
    "cyan_core": "#CFFFF0", "success": "#DDF25A", "error": "#FF5A6E",
}

TIMING = {
    "tile_floor_glow": (16, 10), "desk_screen_on": (16, 12),
    "nexus_core": (16, 10), "pylon": (12, 8), "plant": (12, 8),
    "agent_idle": (12, 8), "agent_work": (16, 14), "agent_talk": (12, 10),
    "agent_done": (12, 15), "agent_error": (10, 8),
}
EXTRA = {
    "fx_ambient": {"frame_w": 64, "frame_h": 64, "frames": 12, "fps": 8,
                   "loop": True, "anchor": [32, 32]},
}
LIGHTS = {
    "key": ((45, 0, -18), 3.0, "#DCE6FF"),
    "rim": ((78, 0, 150), 2.6, "#6FD8C0"),
    "world": (0.50, "#7A70B0"),
}
CRYSTALS = {
    "cyan": ("cyan_deep", "cyan", "cyan_core"),
    "violet": ("violet_cloth", "violet", "violet_light"),
    "wine": ("obsidian", "violet_cloth", "violet"),
    "error": ("#8D2F56", "error", "#FFC0CD"),
}
FLOOR_LUMA = (12, 40)
