"""Theme data of the art pipeline. No Blender, no rendering.

Spec: docs/design/themes.md, sections 2, 3.2, 3.4, 4.1, 4.2 and 4.4; checks P4 and P7.
Run by hand from the repository root:

    python -m unittest discover -s tests/art -v
"""

import copy
import importlib
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.dont_write_bytecode = True

REPO_ROOT = Path(__file__).resolve().parents[2]
ART = REPO_ROOT / "art"
sys.path.insert(0, str(ART))

import spec  # noqa: E402

NEW_THEMES = ("nerazim", "taldarim")

# Section 2, without the six colours that only the app has.
PALETTES = {
    #               nexus      nerazim    taldarim
    "void":         ("#070B18", "#07060D", "#0A0607"),
    "obsidian":     ("#0E1730", "#120F1E", "#170C0E"),
    "navy":         ("#1B2A52", "#221C38", "#2B1417"),
    "slate":        ("#34509A", "#443A66", "#57262B"),
    "slate_light":  ("#4A6BC4", "#6F609C", "#A44A4E"),
    "gold_deep":    ("#8A5A1E", "#776F5C", "#86603F"),
    "gold":         ("#E9B44C", "#DCC088", "#DE9F5E"),
    "gold_light":   ("#FFE2A0", "#F4EACB", "#F6D9AE"),
    "ivory":        ("#E6ECF8", "#E4E1EC", "#F0E4DE"),
    "ivory_shade":  ("#C9D4EE", "#B9B2CE", "#C8BCC0"),
    "teal":         ("#2F8F95", "#3C5F66", "#6E3A2E"),
    "leaf":         ("#1FA58A", "#4B7F6C", "#7A2A22"),
    "violet":       ("#8B5CFF", "#9A7BE0", "#B565D8"),
    "violet_cloth": ("#7A5BD6", "#5B4688", "#5E2B52"),
    "violet_light": ("#C9A8FF", "#CBB8F2", "#E3BDF2"),
    "cyan_deep":    ("#1B8FC9", "#14806F", "#A81A2A"),
    "cyan":         ("#35D6FF", "#2FE0B8", "#FF3B4A"),
    "cyan_core":    ("#C8F6FF", "#CFFFF0", "#FFD8CC"),
    "success":      ("#6BFFB0", "#DDF25A", "#7DF0A8"),
    "error":        ("#FF4D5E", "#FF5A6E", "#FFD028"),
}

# Section 3.2: frames, fps. Agents by state.
TIMING = {
    "tile_floor_a": (1, 1), "tile_floor_b": (1, 1), "tile_floor_glow": (16, 10),
    "desk": (1, 1), "desk_screen_on": (16, 12), "nexus_core": (16, 10),
    "pylon": (12, 8), "plant": (12, 8), "wall_segment": (1, 1), "fx_ambient": (12, 8),
    "idle": (12, 8), "work": (16, 14), "talk": (12, 10), "done": (12, 15), "error": (10, 8),
}

# Section 3.4: angles, strength, colour. The builder may change strengths by up to 25 %.
LIGHTS = {
    "nerazim": {"key": ((45, 0, -18), 3.0, "#DCE6FF"), "rim": ((78, 0, 150), 2.6, "#6FD8C0"),
                "world": (0.50, "#7A70B0")},
    "taldarim": {"key": ((45, 0, -18), 3.2, "#FFE6D6"), "rim": ((78, 0, 150), 2.8, "#FF5A46"),
                 "world": (0.45, "#8A6A70")},
}

REBOUND = ("THEME", "PALETTE", "SPRITES", "TILES", "GROUPS", "RAW_DIR", "PREVIEW_DIR", "BLEND_DIR",
           "OUT_DIR", "MANIFEST", "LIGHTS", "CRYSTALS", "FLOOR_LUMA", "MAX_TRIANGLES", "MAX_BYTES")
MB = 1024 * 1024


def table():
    return {name: copy.deepcopy(getattr(spec, name)) for name in REBOUND}


def upper(palette):
    return {name: colour.upper() for name, colour in palette.items()}


class ThemeDataTests(unittest.TestCase):
    maxDiff = None

    def setUp(self):
        use = getattr(spec, "use", None)
        self.assertTrue(callable(use), "art/spec.py has no use(theme_id)")
        self.addCleanup(use, "nexus")
        use("nexus")

    def test_the_default_theme_is_the_start_value(self):
        self.assertEqual(spec.THEMES, ("nexus", "nerazim", "taldarim"))
        program = "import spec; print(spec.THEME, len(spec.SPRITES), spec.PALETTE['cyan'])"
        proc = subprocess.run([sys.executable, "-B", "-c", program], cwd=ART,
                              capture_output=True, text=True, timeout=30)
        self.assertEqual(proc.stdout.split(), ["nexus", "39", "#35D6FF"], proc.stderr)

    def test_palettes_are_those_of_the_design(self):
        for column, theme in enumerate(spec.THEMES):
            with self.subTest(theme=theme):
                spec.use(theme)
                self.assertEqual(spec.THEME, theme)
                self.assertEqual(upper(spec.PALETTE),
                                 {name: row[column] for name, row in PALETTES.items()})

    def test_folders_and_limits(self):
        cases = {
            "nexus": ("art/.cache/raw", "art/preview", "art/blend", "assets/floor", 60000, 8 * MB),
            "nerazim": ("art/.cache/raw/nerazim", "art/preview/nerazim", "art/blend/nerazim",
                        "assets/themes/nerazim", 120000, 12 * MB),
            "taldarim": ("art/.cache/raw/taldarim", "art/preview/taldarim", "art/blend/taldarim",
                         "assets/themes/taldarim", 120000, 12 * MB),
        }
        for theme, (raw, preview, blend, out, triangles, size) in cases.items():
            with self.subTest(theme=theme):
                spec.use(theme)
                for value, expected in ((spec.RAW_DIR, raw), (spec.PREVIEW_DIR, preview),
                                        (spec.BLEND_DIR, blend), (spec.OUT_DIR, out),
                                        (spec.MANIFEST, out + "/manifest.json")):
                    self.assertEqual(Path(value).resolve(), (REPO_ROOT / expected).resolve())
                self.assertEqual(spec.MAX_TRIANGLES, triangles)
                self.assertEqual(spec.MAX_BYTES, size)

    def test_sprites_of_a_new_theme(self):
        default = copy.deepcopy(spec.SPRITES)
        self.assertEqual(len(default), 39)
        for theme in NEW_THEMES:
            with self.subTest(theme=theme):
                spec.use(theme)
                names = list(default)
                names.insert(names.index("wall_segment") + 1, "fx_ambient")
                self.assertEqual(list(spec.SPRITES), names)
                for name, sprite in spec.SPRITES.items():
                    with self.subTest(sprite=name):
                        key = name.rsplit("_", 1)[1] if name.startswith("agent_") else name
                        self.assertEqual((sprite["frames"], sprite["fps"]), TIMING[key])
                        like = default.get(name, {"frame_w": 64, "frame_h": 64, "loop": True,
                                                  "anchor": [32, 32]})
                        for field in ("frame_w", "frame_h", "loop"):
                            self.assertEqual(sprite[field], like[field], field)
                        self.assertEqual(list(sprite["anchor"]), list(like["anchor"]))
                        self.assertLessEqual(sprite["frame_w"] * sprite["frames"], 8192)
                self.assertEqual(sum(s["frames"] for s in spec.SPRITES.values()), 460)

    def test_the_extra_sprite_belongs_to_the_environment(self):
        default = copy.deepcopy(spec.GROUPS)
        for theme in NEW_THEMES:
            with self.subTest(theme=theme):
                spec.use(theme)
                self.assertEqual(spec.GROUPS["environment"], default["environment"] + ["fx_ambient"])
                self.assertEqual(spec.GROUPS["agents_a"], default["agents_a"])
                self.assertEqual(spec.GROUPS["agents_b"], default["agents_b"])
                self.assertEqual(sorted(spec.TILES),
                                 ["tile_floor_a", "tile_floor_b", "tile_floor_glow"])
                self.assertEqual(spec.select("environment"),
                                 default["environment"] + ["fx_ambient"])
                self.assertEqual(spec.select("fx"), ["fx_ambient"])
        spec.use("nexus")
        with self.assertRaises(ValueError):
            spec.select("fx_ambient")

    def test_lights_crystals_and_floor_brightness(self):
        for theme in NEW_THEMES:
            with self.subTest(theme=theme):
                spec.use(theme)
                self.assertEqual(tuple(spec.FLOOR_LUMA), (12, 40))
                self.assertEqual(set(spec.LIGHTS), {"key", "rim", "world"})
                for name, expected in LIGHTS[theme].items():
                    with self.subTest(light=name):
                        *angles, strength, colour = spec.LIGHTS[name]
                        self.assertEqual([tuple(a) for a in angles], list(expected[:-2]))
                        self.assertAlmostEqual(strength, expected[-2], delta=expected[-2] * 0.2501)
                        self.assertEqual(colour.upper(), expected[-1])
                self.assertEqual(set(spec.CRYSTALS), {"cyan", "violet", "wine", "error"})
                for name, colours in spec.CRYSTALS.items():
                    with self.subTest(crystal=name):
                        self.assertEqual(len(colours), 3)
                        for colour in colours:
                            if colour not in spec.PALETTE:
                                self.assertRegex(colour, r"^#[0-9A-Fa-f]{6}$")

    def test_use_nexus_restores_every_start_value(self):
        start = table()
        for theme in NEW_THEMES:
            with self.subTest(theme=theme):
                spec.use(theme)
                self.assertNotEqual(spec.PALETTE, start["PALETTE"])
                spec.use("nexus")
                self.assertEqual(table(), start)

    def test_one_theme_after_another_leaves_nothing_behind(self):
        spec.use("taldarim")
        direct = table()
        spec.use("nerazim")
        spec.use("taldarim")
        self.assertEqual(table(), direct)

    def test_an_unknown_theme_is_an_error(self):
        for name in ("foo", "", "Nerazim"):
            with self.subTest(name=name):
                with self.assertRaises(ValueError) as caught:
                    spec.use(name)
                self.assertEqual(str(caught.exception), f"--theme: no theme called '{name}'")
                self.assertEqual(spec.THEME, "nexus")

    def test_an_unknown_key_in_the_timing_is_an_error(self):
        data = importlib.import_module("themes.nerazim.data")
        with mock.patch.dict(data.TIMING, {"no_such_sprite": (4, 4)}):
            with self.assertRaises(ValueError):
                spec.use("nerazim")

    def test_a_module_holds_the_documented_extra_sprite(self):
        for theme in NEW_THEMES:
            with self.subTest(theme=theme):
                data = importlib.import_module(f"themes.{theme}.data")
                self.assertEqual(set(data.PALETTE), set(PALETTES))
                self.assertEqual(list(data.EXTRA), ["fx_ambient"])
                extra = dict(data.EXTRA["fx_ambient"])
                extra["anchor"] = list(extra["anchor"])
                self.assertEqual(extra, {"frame_w": 64, "frame_h": 64, "frames": 12, "fps": 8,
                                         "loop": True, "anchor": [32, 32]})


class CommandLineTests(unittest.TestCase):
    """Only scripts that end before any work, or that write to a folder of the test."""

    def test_p4_an_unknown_theme_ends_with_2(self):
        with tempfile.TemporaryDirectory() as scratch:
            for script, more in (("validate.py", ()), ("assemble.py", ("--out", scratch)),
                                 ("preview.py", ("--out", scratch))):
                with self.subTest(script=script):
                    proc = subprocess.run(
                        [sys.executable, "-B", str(ART / script), "--theme", "foo", *more],
                        cwd=REPO_ROOT, capture_output=True, text=True, timeout=60)
                    self.assertEqual(proc.returncode, 2, proc.stdout + proc.stderr)
                    self.assertIn("--theme: no theme called 'foo'", proc.stderr)
            self.assertEqual(list(Path(scratch).iterdir()), [])


if __name__ == "__main__":
    unittest.main()
