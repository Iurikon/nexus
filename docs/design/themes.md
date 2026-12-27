# The Nexus: themes Nerazim and Tal'darim

Profile: `EXECUTOR.md`. Default art and projection: `docs/design/art.md`. App: `docs/design/nexus.md`
section 6, `docs/design/parallel-offices.md`. Baseline: commit 901a9d7 plus the uncommitted work in
the tree on 2026-12-26. Do not stage, commit or revert.

Read sections 1 and 2, then your own: 4 pipeline (`t2`), 5 Nerazim art (`t3`), 6 Tal'darim art (`t4`),
7 app and core (`t6`), 8 tests (`t5`). Art builders also need section 3. Section 9 holds all done checks.

## 1. What changes

- Three themes, one setting for the whole app: `nexus` (default), `nerazim`, `taldarim`. Shown as
  `Nexus`, `Nerazim`, `Tal'darim`.
- Chosen in Settings; applies at once, without a restart or a new run, and is kept in the config.
- `--theme ID` chooses the theme for one launch and is not saved.
- The default look does not change by a pixel, apart from the new THEME section in Settings.
  `assets/floor/` stays byte for byte.
- Theme names may be used as ids and in the UI. In everything else the originality rule of `art.md`
  holds: own shapes, no units, buildings, emblems or glyphs of an existing game. In particular no
  severed or hanging nerve cords, no blades on the wrists, no pyramids, no winged insignia.

**Ownership.** Nobody edits a path of somebody else; send a message instead.

| Who | Paths |
|---|---|
| `t2` | `art/*.py`; first version of `art/themes/*/` (section 4.5), which then passes to `t3` and `t4` |
| `t3` | `art/themes/nerazim/`, `assets/themes/nerazim/` |
| `t4` | `art/themes/taldarim/`, `assets/themes/taldarim/` |
| `t6` | `src/`, `CMakeLists.txt`, `scripts/package_release.py`, `.github/workflows/release.yml`, `packaging/README.txt` |
| `t5` | `tests/` |

**Order.** (1) `t2` hands over the pipeline and the scaffold themes. `t6` and `t5` start at the same
time from sections 2 and 7. (2) `t3` and `t4` in parallel. (3) Reviews `t7`, `t8`.

## 2. Shared contract: ids and palettes

Token names are **roles, not hues**: `cyan` means "energy", `gold` means "trim", `leaf` means "plant".
Python uses `void` for the C++ name `void_blue`; all others are equal.

| Token | nexus | nerazim | taldarim | Role |
|---|---|---|---|---|
| void_blue | `070B18` | `07060D` | `0A0607` | background, shadows, ink on `gold` |
| obsidian | `0E1730` | `120F1E` | `170C0E` | floor, visor, panels |
| navy | `1B2A52` | `221C38` | `2B1417` | second dark, buttons |
| slate | `34509A` | `443A66` | `57262B` | desk top, pressed |
| slate_light | `4A6BC4` | `6F609C` | `A44A4E` | bevels, designer cloth |
| gold_deep | `8A5A1E` | `776F5C` | `86603F` | borders |
| gold | `E9B44C` | `DCC088` | `DE9F5E` | trim, titles, waiting |
| gold_light | `FFE2A0` | `F4EACB` | `F6D9AE` | edge light |
| ivory | `E6ECF8` | `E4E1EC` | `F0E4DE` | text, hands |
| ivory_shade | `C9D4EE` | `B9B2CE` | `C8BCC0` | secondary text |
| teal | `2F8F95` | `3C5F66` | `6E3A2E` | tester cloth |
| leaf | `1FA58A` | `4B7F6C` | `7A2A22` | plant |
| violet | `8B5CFF` | `9A7BE0` | `B565D8` | second energy, answers |
| violet_cloth | `7A5BD6` | `5B4688` | `5E2B52` | artist cloth |
| violet_light | `C9A8FF` | `CBB8F2` | `E3BDF2` | highlights of it |
| cyan_deep | `1B8FC9` | `14806F` | `A81A2A` | shaded energy |
| cyan | `35D6FF` | `2FE0B8` | `FF3B4A` | energy, running, focus |
| cyan_core | `C8F6FF` | `CFFFF0` | `FFD8CC` | eyes, hot centres |
| success | `6BFFB0` | `DDF25A` | `7DF0A8` | done only |
| error | `FF4D5E` | `FF5A6E` | `FFD028` | error only |
| strip | `0E162C` | `0F0C1A` | `130A0B` | behind tabs |
| tab | `141F3D` | `181428` | `1E1012` | tab |
| hover | `263B72` | `332A54` | `3E1C20` | hover |
| field_dark | `0A1226` | `0B0915` | `100809` | composer field |
| danger_fill | `5A1F33` | `571B30` | `5C4410` | face of a danger button |
| syntax_type | `A1B3C9` | `A3A0BC` | `BBA8A2` | code comments (the literal in `code_editor.cpp`) |

The last six are for the app only and are not in Python.

**Red energy is not an error; green energy is not a success.**

- *Tal'darim*: red means "alive". An error is **hazard yellow** and the red **goes out**: cracks and
  rings turn dark, the figure slumps, the eyes are slanted and yellow, the "!" glyph blinks.
- *Nerazim*: energy is blue-green; success is **chartreuse**, 90° of hue away. An error stays red.
- A state always has a shape too (check, "!", hourglass, spinner). Those shapes are the same in all themes.
- Additions and deletions in source control use `success` and `error` with their existing `+`, `-` and letters.

*Measured* with these values: on strip, tab, hover and navy, `ivory` ≥ 10.2 (Nerazim), 12.1
(Tal'darim); `gold` ≥ 7.5, 6.6; `ivory_shade` ≥ 6.5, 8.2. `gold_deep` on strip 3.9, 3.5. `void_blue`
on `gold` 11.5, 8.9. Least CIE76 distance among cyan, gold, success and error: 48 and 43. Provider
colours on navy ≥ 4.4 and 4.6. The brand colours do not change in any theme.

## 3. Art direction

### 3.1 Rules for both themes

- Projection, frame sizes, anchors, drawing order, glyph place, colour management and the ban on bloom:
  as in `art.md`. New shapes and motion are required; the default builders with other colours are not enough.
- **Sizes that the app relies on** (BU; agent's origin on the ground, facing -Y, local +X is screen right):
  - Desk: footprint `x -1..1, y -0.5..0.5`; top surface at z 0.42; for `x > -0.25` nothing above z 0.52.
    The screen stays within `x -0.98..-0.28`, `z 0.52..1.12`.
  - Agent: turned 25° (`FACING`); head centre z 1.10; all parts within z 1.95 and `|x + y| <= 0.92`; props at
    z ≥ 0.62; chest at z 0.70 to 0.85, because messages start there.
  - Glyph box: frame pixels x 98..122, y 20..44. Nothing but the glyph enters it. So above z 1.5 stay within
    0.32 BU to the right of the centre; go left instead.
  - Wall: posts centred on `x ±0.5`, same section on both, so that neighbours and the mirrored side share them.
  - Tiles: the outer edge band is identical on all three tiles; channels of the glow tile reach the studs at 0.48 BU.
- **Eyes**: two, `cyan_core`, at `x ±0.08, z 1.10`, at least 6 px high together with the halo at zoom 1. Visible in every frame, except for
  one blink frame per loop.
- **Provider marks**: the app draws a coloured outline round the desk. Keep energy lines off the outer 0.06 BU of the
  desk footprint at ground level. The app adds a `void_blue` line 1.5 px wider under that outline (section 7.7).
- **Value ladder** (luma in the final PNG):

| Layer | Nerazim | Tal'darim |
|---|---|---|
| Void | < 12 | < 12 |
| Floor, without glow | 12 to 40 | 12 to 40 |
| Desk top, walls | 45 to 95 | 40 to 90 |
| Trim (`gold`) | 140 to 200 | 110 to 175 |
| Masks and hands | 180 to 235 | 180 to 235 |
| Energy | 140 to 245 | 85 to 235 |

  Red is dark by nature, so every Tal'darim energy line has a `cyan_core` centre at least 1 px wide.

### 3.2 Timing, equal in both themes

| Sprite | Frames @ fps | Sprite | Frames @ fps |
|---|---|---|---|
| `tile_floor_glow` | 16 @ 10 | `agent_*_idle` | 12 @ 8 |
| `desk_screen_on` | 16 @ 12 | `agent_*_work` | 16 @ 14 |
| `nexus_core` | 16 @ 10 | `agent_*_talk` | 12 @ 10 |
| `pylon` | 12 @ 8 | `agent_*_done` | 12 @ 15, no loop (exactly 800 ms, the app's limit) |
| `plant` | 12 @ 8 | `agent_*_error` | 10 @ 8 |
| `fx_ambient` (new) | 12 @ 8 | `tile_floor_a`, `_b`, `desk`, `wall_segment` | 1 @ 1 |

40 sprites, 460 frames, 46.5 MB of pixels or 62 MB with mipmaps. `fx_ambient`: frame 64x64, anchor 32, 32, loop. Phase
is `p = i / frames`; write poses as functions of `p`, never as tables by frame number.

### 3.3 Common state meaning

Same meaning as in `art.md`, so that a state is learned once:

| State | Must read as |
|---|---|
| `idle` | calm, prop still, one blink |
| `work` | leaning in, eyes 70 % high, the role's action |
| `talk` | open hand up to z 0.95, bright eyes; bubble glyph with three dots lit in turn |
| `done` | rise by p 0.35, both hands up, prop raised; settles by p 0.85 and holds; check glyph in `success` grows over p 0.2 to 0.5; eyes are happy arcs |
| `error` | slump, hands at the desk edge, prop dimmed; "!" glyph in `error`, 100/60 %; slanted eyes in `error`, one flickers |

Glyphs are 18 to 20 px high with a 1 to 2 px `void` outline. Only the frame of a glyph is themed: a thin
crescent under it in Nerazim, two short spikes beside it in Tal'darim.

### 3.4 Lights

Same directions as the default rig, so that shading of neighbours agrees.

| | Key (45, 0, -18) | Rim (78, 0, 150) | World |
|---|---|---|---|
| Nerazim | 3.0 `#DCE6FF` | 2.6 `#6FD8C0` | 0.50 `#7A70B0` |
| Tal'darim | 3.2 `#FFE6D6` | 2.8 `#FF5A46` | 0.45 `#8A6A70` |

The theme's builder may change strengths by up to 25 % in `data.py` to meet the value ladder.

## 4. Pipeline (`t2`)

### 4.1 Interface of `spec.py`

One process renders one theme. `python` without `--theme` behaves as today.

```python
THEMES = ("nexus", "nerazim", "taldarim")
THEME = "nexus"
def use(theme_id): ...   # rebinds the globals below; ValueError "--theme: no theme called 'x'"
```

`use` rebinds `THEME, PALETTE, SPRITES, TILES, GROUPS, RAW_DIR, PREVIEW_DIR, BLEND_DIR, OUT_DIR, MANIFEST` and the new
`LIGHTS, CRYSTALS, FLOOR_LUMA, MAX_TRIANGLES, MAX_BYTES`. `use("nexus")` restores the start values. Other scripts
always read `spec.X` at call time: no `from spec import X`, and no value computed from the palette on import
(`assemble.VOID` becomes a function; in `lib.py` the crystal table, the lights, and "void" and "cyan" of `ground`).

| | nexus | nerazim, taldarim |
|---|---|---|
| `RAW_DIR` | `art/.cache/raw` | `art/.cache/raw/<id>` |
| `PREVIEW_DIR` | `art/preview` | `art/preview/<id>` |
| `BLEND_DIR` | `art/blend` | `art/blend/<id>` |
| `OUT_DIR` | `assets/floor` | `assets/themes/<id>` |
| `MAX_TRIANGLES` per sprite | 60 000 | 120 000 |
| `MAX_BYTES` of the folder | 8 MB | 12 MB |

### 4.2 Interface of a theme module

`art/themes/<id>/`, imported as `themes.<id>.data` and so on (no `__init__.py` needed):

```python
# data.py: plain data, no bpy, no Pillow; read by both Pythons
PALETTE    = {"void": "#07060D", ...}             # the 20 keys of spec.PALETTE
TIMING     = {"nexus_core": (16, 10), "agent_idle": (12, 8), ...}   # frames, fps; absent: default
EXTRA      = {"fx_ambient": {"frame_w": 64, "frame_h": 64, "frames": 12, "fps": 8,
                             "loop": True, "anchor": [32, 32]}}
LIGHTS     = {"key": ((45, 0, -18), 3.0, "#DCE6FF"), "rim": (...), "world": (0.50, "#7A70B0")}
CRYSTALS   = {"cyan": (deep, mid, core), "violet": (...), "wine": (...), "error": (...)}  # palette keys or hex
FLOOR_LUMA = (12, 40)

# environment.py
BUILDERS = {name: build}                          # each sprite that is no agent, EXTRA too; build(kit, i, n)

# agents.py
def build(kit, i, n): ...                         # role from kit.role, state from kit.name
```

Further files such as `shapes.py` are the theme's own business. A theme module may import `lib` and `spec`, never another theme.
`w`, `h`, `anchor` and `loop` of a default sprite cannot be changed by a theme: `use` raises `ValueError` for an unknown key in `TIMING`.
Extras come after `wall_segment`, before the agents, and belong to the group `environment`.

### 4.3 Additions to `lib.py`

| Name | What |
|---|---|
| `Kit.lit(obj, colour, metallic=0, roughness=0.5, specular=0.3)` | any Principled surface: dull bone, polished iron |
| `Kit.veil(obj, colour, alpha, fade=None)` | lit cloth or smoke mixed with Transparent, `BLENDED`; `fade=(z0, z1)` makes it vanish between two heights |
| `Kit.crack(obj, base, hot, core, heat, scale=6, width=0.04)` | dark matte surface with procedural Voronoi cracks (distance to edge); `heat` 0 is dark, 1 is full `hot` with `core` in the middle. Object coordinates, no textures |
| `cached(key, make)` | public name for the mesh cache |

Follow the argument order of the existing `Kit` methods if it differs from this table, and say so in the message to `t3` and `t4`.
Existing names and results stay. No image textures, no simulation, no randomness without a fixed seed.

### 4.4 Command lines

```
python art/build.py    [--theme ID] [--only NAMES] [--jobs 1-4] [--blend] [--draft]
python art/assemble.py [--theme ID] [--only NAMES] [--raw DIR] [--out DIR]
python art/validate.py [--theme ID] [MANIFEST]
python art/preview.py  [--theme ID] [--manifest FILE] [--out DIR]
blender ... --python art/render.py -- [--theme ID] [--only NAMES] [--out DIR] [--save-blend FILE] [--frame N]
```

- Unknown theme: the text of the `ValueError` on stderr, exit 2.
- `--draft` needs a theme other than `nexus` (else exit 2). It writes the manifest and previews with the strips that exist and skips `validate`.
- `build.py` passes `--theme` to every stage. Defaults of `--raw`, `--out`, `--manifest` are set after `spec.use`.

**Validator, per theme.** All rules of `art.md` hold with the table of `spec.use`: exact manifest, sizes, tile mask, edge band,
glow channel, transparent ring, bleed, motion. For `done`, motion is checked over all pairs with both frames before p 0.7; for `nexus` it stays pairs 0 to 5.
From the theme: `FLOOR_LUMA`, `MAX_BYTES`. `fx_ambient` needs covered area ≥ 3 % at alpha > 24. New rules, only for the two new themes:

| Rule | Limit |
|---|---|
| frames | from the default's count to 24, and strip width ≤ 8192 px |
| fps | 4 to 24; `done` lasts ≤ 800 ms |
| roles differ | alpha > 128 masks of `idle` frame 0, each pair of roles: intersection over union ≤ 0.80 (default today: 0.64 to 0.78) |
| not a recolour | the same mask against the default's sprite of that name, for agents (`idle`), `desk`, `nexus_core`, `pylon`, `plant`: ≤ 0.85 |
| glyph box free | `idle` and `work`: no pixel with alpha > 128 in x 98..122, y 20..44 |

**Preview images** in `art/preview/<id>/`: the six of `art.md`, their colours from `spec.PALETTE`, plus `compare.png`: per sprite the default and the theme's frame 0
side by side, and `states.png`: per role and state eight evenly spaced frames at zoom 2.

### 4.5 Scaffold

Deliver both `data.py` (from sections 2, 3.2, 3.4), and for each theme an `environment.py` and `agents.py` that call the
default builders. Default `agents.build` uses tables by frame number, so map `i` to the nearest default frame. `fx_ambient` is a soft halo card that pulses.
Build both with `--draft` so that `assets/themes/<id>/manifest.json` exists for the app. `validate` is expected to fail on "not a recolour".

### 4.6 Proof that the default is untouched

Before the first change, render `tile_floor_glow,desk,nexus_core,agent_lead_work,agent_artist_done` with the old code into a scratch folder below `art/.cache/`
and assemble it with `--out` into another (missing strips can be copied from `assets/floor`). Repeat with the new code. The PNG files must be equal byte for byte. If two runs of the *old*
code already differ, compare pixels with a tolerance of 1 and say so.

## 5. Nerazim art (`t3`)

**Idea**: exiles who live in shadow and carry little: bone, cloth, and a cold light that leaks.
**Form**: thin crescents, never closed; one-sided balance (heavy on the left, trailing on the right); hanging and wrapped cloth; parts
that fade into smoke at the lower end. No straight edge longer than 0.4 BU except tiles, desk and wall. No mirror symmetry in any figure.
**Materials**: `gold` is weathered bone-silver, `Kit.lit` metallic 0.1, roughness 0.65. Cloth: matte, roughness 0.8, hem always `Kit.veil` with fade.
Stone: matte. Energy: crystal and glow, always half covered by something dark. Halo peak ≤ 0.35.
**Motion**: slow, eased, never in step. Parts trail: head 0.05, hands 0.10, cloth 0.18 of a loop behind the body. Things appear and vanish by fading, not by popping.

### 5.1 Environment

| Sprite | Shape and size (BU) | Loop |
|---|---|---|
| `tile_floor_a` | Slab of `obsidian`, corners of the inner face worn round (r 0.06); two hairline arcs in `navy`, r 0.62 round one corner. Studs: bone crescents, 0.05 | |
| `tile_floor_b` | Same slab; one large open crescent inlay in `navy`/`slate`, r 0.30, thickness 0.09 at the belly, tips up-left; three small dots along its opening | |
| `tile_floor_glow` | Broken ring: two arcs of 140° and 110°, r 0.25 and 0.20, off-centre by 0.03, in `cyan`; four channels to the studs that swell and thin between 1.5 and 3 px | light runs along the channels in turn; a wisp of `veil` crosses the ring |
| `desk` | One long crescent slab, z 0.34 to 0.42, thick on the left end (depth 0.46), 0.30 deep on the right; bone rim along the front only; draped `violet_cloth` over the left end, hanging to z 0.12 with a torn, fading hem; two curved ribs below, no keel; low bowl with a `cyan` ember at `x 0.70`, up to z 0.50 | |
| `desk_screen_on` | A torn sheet of light: 0.62 x 0.46 at the default place, left edge a crescent arc, right edge ragged into 5 strips; seven text lines of different lengths; a small crescent moon dial, r 0.11, at the left | lines drift upwards by one pattern; strips flutter ±1.5 px |
| `nexus_core` | Two low, off-centre round steps, r 1.35 and 0.95, z 0.24, the upper shifted 0.12 to the left. Three bone crescents of different height (z 2.55, 1.75, 1.15) rise like a broken moon round a **void orb**, r 0.42 at z 1.45: near black, with a thin `cyan` rim and a violet inner glow. Four strips of cloth hang from the tallest. Seven shards of stone float round it | orb breathes ±4 %, rim light travels round it, smoke pours down the steps and fades, shards turn 1/7 turn |
| `pylon` | Leaning bone staff, foot r 0.20, bent like a reed to z 1.45, tip hanging to the left; from it a cage of two crescents with a `cyan` flame, r 0.13 at z 1.05; short wrapped cloth at z 0.55 | cage swings ±5°, flame flickers softly, one wisp rises |
| `plant` | Cracked bowl, r 0.21, on z 0.08; five drooping fern fronds in `leaf`, one much longer to the left (0.36), up to z 0.80; four pale bell flowers, `cyan_core` inside | fronds sway 2 px, bells open and close by turns, spores drift down |
| `wall_segment` | Plinth to z 0.14; posts: bone staves with a hooked tip, z 1.05; between them a hanging veil in `violet_cloth`, 45 % opaque, sagging from z 0.92 at the posts to 0.74, ragged hem at z 0.24; one thin `cyan` stitch line | |
| `fx_ambient` | A curl of smoke, 44 px wide, `violet_light` to `cyan_deep`, peak alpha 0.30 | uncurls and fades at both ends of the loop |

### 5.2 Body

| Part | Size (BU) |
|---|---|
| Lower body | wrapped cloth from z 0.50 (r 0.21) to 0.22, then three `veil` tatters of different length, longest to z 0.06 at the right rear; no tail crystal |
| Torso | z 0.47 to 0.87, r 0.20 to 0.14, leaning 4° left; two crossing wraps; a `cyan` seam, 1.5 px, from left shoulder to right hip |
| Shoulders | left: one thin bone crescent, 0.20 x 0.14 x 0.10 at `x -0.28, z 0.86`, tip up; right: a cloth fall from z 0.86 to 0.55 |
| Hands | r 0.065, wrapped, at `(±0.23, -0.27, 0.70)`; bone finger caps |
| Head | z 1.10, r 0.225, `ivory` half mask covering the left 60 % of the face with a crescent edge; the rest `obsidian` |
| Eyes | default place; the one outside the mask has a wider halo |

### 5.3 Roles

| Role | Headgear | Cloth | Prop | Silhouette key |
|---|---|---|---|---|
| `designer` | Tilted, very thin crescent brim, r 0.42, open at the right, with a veil hanging from it at the left to z 0.85 | slate_light | long bone needle, 0.36; a floating scroll of light 0.30 x 0.38 | half moon, hanging veil |
| `tester` | Bare head, bandaged; one long curved antenna to the left with a lantern bead at `x -0.34, z 1.62`; a short one at the right to z 1.40 | teal | hanging censer on a 0.16 cord with a `violet` ember, r 0.09 | one long arc with bead |
| `implementer` | Heavy cowl with a flat, forward peak, 0.46 wide, to z 1.38; no point | slate | one large bone gauntlet, left, 1.6 times; a curved chisel at the right; three floating, unfinished arc pieces | big single hand, low cowl |
| `reviewer` | Tall narrow hood, folded over at z 1.75 towards the left, tip at `x -0.30, z 1.55` | ivory_shade | thin crescent-framed lens, r 0.19, on a long stem at `x 0.38`; a string of tally beads | bent hood, crescent ring |
| `artist` | Loose turban, 0.52 wide, z 1.15 to 1.48, end of the scarf flying to the left to `x -0.55` | violet_cloth | brush, 0.60, with a smoking tip; three floating drops of paint | streaming scarf |
| `lead` | Three nested bone crescents standing on the head like a rising moon, tips up, outermost 0.50 wide, middle tip z 1.85; long half cape on the left to z 0.25 | navy, ivory lining | void orb, r 0.11, held over one palm, with a loose ring | moon crown, one-sided cape |

### 5.4 Motion

| State | Motion |
|---|---|
| `idle` | bob ±0.025; tatters wave; once per loop the whole lower half fades to 60 % and returns; blink at p 0.6 |
| `work` | lean 7°, bob ±0.01; the seam brightens from hip to shoulder with each stroke |
| `talk` | turns 10° left and back with a pause at the end; the free hand opens slowly and a wisp leaves the palm |
| `done` | sinks 0.03 (p 0 to 0.1), rises 0.10 out of its own smoke with the cloth spreading, then settles; cloth lands last (p 0.85) |
| `error` | body 0.06 lower, head 16° to the left; seam and ember go out; figure flickers between 100 and 65 % opacity, mask and eyes never below 100 %; tatters hang still |

Work, over one loop of 16 frames:

- `designer`: the needle draws one crescent on the scroll; at p 0.75 the line glows, then sinks into the sheet.
- `tester`: the censer swings through ±25°; at each turning point smoke puffs; at p 0.5 the ember flares and a thin ring scans downwards.
- `implementer`: chisel shaves twice (p 0.25, 0.70); pieces of arc fade in from shadow and join to a ring, which turns away.
- `reviewer`: the lens glides across the face in a shallow arc; the eye behind it is 1.5 times larger; one bead per half loop slides over.
- `artist`: one long S-shaped stroke; the ribbon goes from `violet` to `cyan` and breaks up into smoke.
- `lead`: three sparks leave the orb one by one, circle the crown at different heights and fade back into the palm.

## 6. Tal'darim art (`t4`)

**Idea**: a cult that wants to rise: iron, ritual, and heat held in by force.
**Form**: long triangles and hooks, hard mirror symmetry about the centre plane, edges sharp (bevel ≤ 0.008), spikes in odd counts with the longest in the middle.
Separate blades float round a centre. No round outline except rings, and rings are always cut into segments.
**Materials**: iron: `Kit.lit` `obsidian`/`navy`, metallic 0.35, roughness 0.35. Trim (`gold`): copper-bronze, only on edges ≤ 0.03 wide. Heat: `Kit.crack`.
Energy: `cyan_deep` outside, `cyan`, `cyan_core` in the middle. Halo peak 0.45.
**Motion**: hold, then snap: a move takes at most 20 % of the loop, with an overshoot of 10 %, then a hold. All parts on one beat. Rings turn in steps, not evenly.
Apart from the glyph, `error` yellow appears only on eyes in the `error` state.

### 6.1 Environment

| Sprite | Shape and size (BU) | Loop |
|---|---|---|
| `tile_floor_a` | Iron plate, inner face cut at the corners by 0.10 (octagon); a cross of two hairline grooves in `navy`. Studs: 4-sided rivets, 0.05 | |
| `tile_floor_b` | Same plate; four spearheads in `navy`/`slate` pointing at the centre, 0.22 long, 0.12 wide; a cold crack through one | |
| `tile_floor_glow` | Square ring turned 45°, half-diagonal 0.26, of four separate bars with a `cyan_core` centre; four straight channels to the studs, each with one barb pair at 0.36 | bars light up one after another, then all flash and decay; channels pulse outwards |
| `desk` | Altar-like slab, z 0.32 to 0.42, front edge a shallow V with the point in the middle (y -0.46, ends -0.38); three forward spikes at each end, longest 0.14; molten cracks in the front face, not on the top; two wedge legs meeting in a point at z 0.06; four chain links from each end to the legs; a short stylus holder at `x 0.72`, up to z 0.50 | |
| `desk_screen_on` | Three upright shards, together 0.62 x 0.46 at the default place, the middle one tallest, gaps 0.02; bars of data as slanted strokes; a small gauge of three stacked chevrons at the left, in `cyan` (no lone triangle, which would read as a warning) | strokes jump up one row every quarter loop; shard edges flash with it |
| `nexus_core` | Two octagonal steps, r 1.35 and 0.92, z 0.28, molten cracks in the risers. Six blades, alternately z 2.70 and 1.90, r 0.95 at the base, lean **inwards** to r 0.35; between them a **burning core**: a faceted 6-sided spindle, r 0.36, z 0.75 to 2.05, black shell cut by `cyan` gaps, `cyan_core` inside. Two segmented rings, r 0.72, level at z 1.10 and 1.70; four taut chains from the blades to the steps | shell opens by 0.06 and slams shut; rings turn 60° in two steps, one each way; embers rise |
| `pylon` | Three-sided iron spike, base r 0.24, to z 1.50, split lengthwise by a gap of 0.05 from z 0.35 to 1.20 with fire in it; two hooks at z 1.05, 0.20 wide each | fire climbs the gap, hooks open 6° when it arrives |
| `plant` | Iron tripod, r 0.22, z 0.10 to 0.28; nine blade-like leaves in `leaf` with `cyan` edges in a symmetric fan up to z 0.85, spread 0.34; middle: one thorny bud | leaves snap closed by 8° and slowly open; bud glows when closed |
| `wall_segment` | Plinth to z 0.18 with cracks; square posts, 0.05 half width, spike to z 1.05; three crossed bars between them, up to z 0.86, forming sharp diamonds, with a dark `cyan_deep` panel, 25 % opaque, behind | |
| `fx_ambient` | One ember, 5 px, with a short tail of 12 px, upwards | flares at p 0.3, dies at p 0.9 |

### 6.2 Body

| Part | Size (BU) |
|---|---|
| Lower body | three iron blades that meet at the tip: z 0.52 (r 0.20) to 0.10; a `cyan` gap between them; round it, at z 0.36, a ritual ring of six segments, r 0.27, tilted 0° |
| Torso | inverted wedge, 6-sided, z 0.47 to 0.88, r 0.13 to 0.23; V-shaped crack on the chest, 3 px |
| Shoulders | at `x ±0.29, z 0.86`: two blades each, 0.24 and 0.15 long, pointing out and up 35° |
| Hands | iron, 4-sided, r 0.075, three claw plates, at `(±0.23, -0.27, 0.70)`; palms `ivory` so that they stand out |
| Head | z 1.10, faceted helm, half-size 0.20 x 0.20 x 0.22, `ivory` faceplate with a pointed chin at z 0.88; dark V-shaped visor |
| Eyes | default place, slanted 12° inwards, `cyan_core` with a `cyan` halo |

### 6.3 Roles

| Role | Headgear | Cloth (tabard z 0.50 to 0.80 and back plate) | Prop | Silhouette key |
|---|---|---|---|---|
| `designer` | Flat ring of eight blades, r 0.42, at z 1.36, like a cut sun wheel, level | slate_light | pair of iron dividers, 0.30; a hanging plate of light, 0.32 x 0.36, diamond-cut | wide spiked disc |
| `tester` | Two straight prongs in a V, tips at `x ±0.30, z 1.62`, with a red arc between them now and then | teal | three-pronged probe, 0.40, with a caged vial of `violet` | tuning-fork V |
| `implementer` | Anvil helm: flat top 0.54 x 0.40 at z 1.40, two side plates down to z 0.95 | slate | hammer with a wedge head, 0.22 x 0.14, on a 0.36 shaft; a glowing billet | block and hammer |
| `reviewer` | Single tall blade crest, front to back, z 1.32 to 1.88, 0.06 wide, two short ones beside it | ivory_shade | triangular lens frame, side 0.34, at `x 0.38`; slab of verdicts in the other hand | single fin plus triangle |
| `artist` | Fan of five swept feather blades, all to the back, from z 1.25 to 1.75, spread 0.60, longest in the middle | violet_cloth | ritual brush-blade, 0.62; ring of four pigment shards | fan |
| `lead` | Crown of five spikes, middle to z 1.90, outer ones at `x ±0.30, z 1.48`; shoulder blades 1.5 times longer; short iron mantle | navy | sceptre: burning core, r 0.09, in a claw at z 1.00, with two segmented rings | crown, widest shoulders |

### 6.4 Motion

| State | Motion |
|---|---|
| `idle` | bob ±0.015; chest crack beats twice, close together, then rests; ring steps by 60°; blink at p 0.6 |
| `work` | lean 8°; each strike: draw back, snap, hold; the ring stops during a strike |
| `talk` | chin lifts, one arm cuts outwards in 2 frames and holds; second, smaller cut to the other side; shoulder blades flare 8° with each |
| `done` | crouch 0.04, snap up 0.12 (p 0.1 to 0.2), arms straight up, blades fan out, ring bursts to r 0.36 and closes; hard stop at p 0.7, embers fade by 0.85 |
| `error` | body 0.06 lower, head 15° down to one side; crack, ring and prop go **dark**, two ring segments hang 0.08 lower; a jolt of 0.015 twice per loop; shoulder blades fold down |

Work, over one loop of 16 frames:

- `designer`: dividers stab twice; between the points a sharp star is cut into the plate; it flashes and clears at p 0.95.
- `tester`: the probe strikes, a red arc jumps between the prongs, the vial boils and calms.
- `implementer`: two hammer blows (p 0.25, 0.75); the billet flares and gets longer, then folds back; six embers per blow.
- `reviewer`: the triangle snaps in front of the face, holds with one enlarged eye, snaps back; a verdict line burns into the slab.
- `artist`: three straight slashes make a triangle of light, `violet` to `cyan`; it bursts into shards.
- `lead`: the sceptre strikes down; three bolts leave in a fan, stop, and are drawn back into the core together.

## 7. App and core (`t6`)

### 7.1 Core

`src/core/nexus/config.h`: `std::string theme = "nexus";` as the last member of `Config`. `config.cpp` reads and writes the key `"theme"`. Core does
not know the valid ids: any string is kept as it is, also when saved again. Absent or not a string: `nexus`. `revision` and `schema` do not change.

### 7.2 `src/app/theme_model.h`, `.cpp` (in `nexus_ui`, no ImGui, no raylib)

```cpp
namespace nexus::app {
enum class ThemeId { nexus, nerazim, taldarim };
inline constexpr std::array<ThemeId, 3> kThemes{ThemeId::nexus, ThemeId::nerazim, ThemeId::taldarim};

std::string_view theme_key(ThemeId);                       // "nexus", "nerazim", "taldarim"
std::string_view theme_name(ThemeId);                      // "Nexus", "Nerazim", "Tal'darim"
std::optional<ThemeId> parse_theme(std::string_view key);  // exact and case-sensitive
ThemeId theme_or_default(std::string_view key);            // nexus for anything unknown
std::filesystem::path theme_folder(ThemeId);               // relative to assets: "floor", "themes/nerazim", ...

const Palette& palette_of(ThemeId);
ThemeId active_theme();                                    // nexus at start
void set_active_theme(ThemeId);                            // UI thread, only between two frames

enum class Corner { cut, crescent, barbed };
struct ThemeShape { Corner corner; float line; bool barbs; };
ThemeShape theme_shape(ThemeId);      // {cut,1,false} {crescent,1,false} {barbed,2,true}

struct CornerPath { std::array<Vec2, 20> points{}; int count = 0; };
CornerPath corner_path(Corner, Vec2 min, Vec2 max, float cut);   // convex, clockwise on screen, inside the rectangle
}
```

`corner_path`, after `cut = clamp(cut, 0, half of the shorter side)`:

- `cut`: exactly the six points of today's `cut_path`, in that order: `(min.x+cut, min.y) (max.x, min.y) (max.x, max.y-cut) (max.x-cut, max.y) (min.x, max.y) (min.x, min.y+cut)`.
- `crescent`: `r = min(1.6 * cut, half of the shorter side)`. `min`; arc round the upper right corner from `(max.x-r, min.y)` to `(max.x, min.y+r)` in 7 points; `max`; arc round the lower left corner from
  `(min.x+r, max.y)` to `(min.x, max.y-r)` in 7 points. 16 points.
- `barbed`: all four corners cut, 8 points, starting at `(min.x+cut, min.y)`.

### 7.3 `src/app/palette.h` and `chrome.h`

```cpp
struct Palette { std::uint32_t void_blue, obsidian, /* ... order of section 2 ... */ danger_fill, syntax_type; };
namespace palette {
namespace detail { inline constexpr Palette nexus{/* section 2 */}; inline constinit Palette active = nexus; }
inline constexpr const std::uint32_t& gold = detail::active.gold;     // one for each member except strip, tab, hover
}
namespace chrome { inline constexpr const std::uint32_t& strip = palette::detail::active.strip; }  // also tab, hover
```

Call sites keep their spelling and read the active colour. Only `set_active_theme` writes `active`. Each `constexpr` copy of a colour stops compiling: make it a local value.
Find `static` copies with a search; `code_editor.cpp:113` is one. Do not keep colours in objects that live longer than a frame; parsed Markdown must hold token
kinds, or be built again when `active_theme()` changes.

**Literals to replace**: `panels.cpp:1319` → `field_dark`; `code_editor.cpp:114` → `syntax_type`; `theme.cpp:433` → `danger_fill`;
`win_shell.cpp:511-513` → `void_blue`, `gold`, `gold_deep`; `sprite_store.cpp` placeholders: in the `nexus` theme they keep their values, in the others use `cyan_deep` for `14566F`,
`leaf` for `147560`, `obsidian` for `0A2A2E 101B3A`, `navy` for `123048 1A2C5C 17254A`, `ivory_shade` for `9AA8D0 A9B6DA`, `void_blue` for `070C1C`,
`slate` for `1F3060`, `cyan` for `25A6CC`. Brand colours in `agent_windows.cpp` stay. The gem facets (white, black) stay.

### 7.4 Arguments (`app_args`)

`AppArgs` gets, at the end, `std::optional<ThemeId> theme;` and `std::optional<ThemeId> switch_from;`.

| Input | Result |
|---|---|
| `--theme nerazim` | `theme == ThemeId::nerazim`; valid with and without `--demo`, `--screenshot` |
| `--theme Nerazim` | error `Invalid value for --theme: Nerazim` |
| `--theme` as the last word | error `Missing value for --theme` |
| given twice | the last one counts |
| `--switch-from nexus --theme taldarim --demo --screenshot a.png` | both set |
| `--switch-from nexus` without `--demo` or without `--screenshot` | error `--switch-from needs --demo and --screenshot`, checked after all words and after the check of `--offices` |

`--switch-from A` starts the demo in A and switches to `--theme` (or `nexus`) at 1000 ms of the screenshot clock. It exists to capture the transition.

### 7.5 `src/app/theme_effects.h`, `.cpp` (in `nexus_ui`, no ImGui, no raylib)

```cpp
inline constexpr std::int64_t kRevealMs = 900;
inline constexpr int kRevealColumns = 24, kRevealRows = 14, kMotes = 24;

struct RevealCell { float alpha = 1, dx = 0, dy = 0, turn = 0; };   // of the old picture; dx, dy in pixels at 100 %, turn in degrees
RevealCell reveal_cell(ThemeId to, int column, int row, std::int64_t elapsed_ms);

struct Mote { float column = 0, row = 0, height = 0, scale = 1, alpha = 0; std::int64_t age_ms = 0; };
std::vector<Mote> ambient_motes(ThemeId, int slot, std::int64_t now_ms);
```

- `reveal_cell`: at `elapsed <= 0` always `{1, 0, 0, 0}`; at `elapsed >= kRevealMs` alpha 0. Alpha never rises over time. Each cell fades over 300 ms after its own delay of 0 to 600 ms. No random state: the delay comes from `to`, column and row.
  - to `nexus`: delay grows from left to right; no movement.
  - to `nerazim`: delay from a smooth hash plus height (bottom first); `dy` to -26, `dx` ±10: it goes up in smoke.
  - to `taldarim`: delay grows with the distance from the centre; `dy` to +70, accelerating, `turn` to ±35: shards that fall.
- `ambient_motes`: `nexus` gives none; the others exactly 24 per office, the same for the same input. `column` in 0..16, `row` in 0..12 (the room's grid), alpha in 0..1, scale in 0.6..1.4, `age_ms >= 0`.
  Nerazim: height 0 to 20, drifting 0.4 tiles per second at most, life 9 s. Tal'darim: height 0 to 160 rising, life 3 s. At birth and death alpha is 0.

### 7.6 Loading and switching

- `find_art()` becomes `find_assets()` and returns the nearest `assets` folder (or empty). `FloorView(const std::filesystem::path& assets, ThemeId)`.
- `SpriteStore`: the constructor takes the folder and loads nothing. `bool load(int budget_ms)` loads strips until the budget is used, at least one per call, and returns true when complete; a negative budget loads everything.
  `const Strip* find(name) const` returns null if there is none; used for `fx_ambient`. `get` works as today after loading.
- Start: theme is `args.switch_from`, else `args.theme`, else `theme_or_default(config.theme)`; in demo mode the config is the default. Read the config with `load_config(host, error)` before the window opens, so that the first frame has the right theme. Load everything at once at start and in screenshot mode.
- `std::optional<ThemeId> Panels::take_theme_request()`; `main.cpp` asks before each frame. A request for the active theme does nothing. Otherwise, before the frame begins: `set_active_theme`, `apply_theme(scale)`, `style_title_bar`, `set_icon`, `floor.show_theme(id, now_ms)`.
- `void FloorView::show_theme(ThemeId, std::int64_t now_ms)`: keeps the last picture of the floor as the old one, loads the new store with 6 ms per frame, and draws the old picture until it is ready (at most 1.5 s). Then the reveal runs for `kRevealMs` over the live new scene.
  Then the old store and picture are released. `ground_frame_` becomes -1 at the first draw with the new store. Labels, bubbles and clicks work throughout.
- Another switch while loading: drop the half-loaded store, keep the old picture. During a reveal: the reveal ends at once. Never more than two stores.
- If the size of the floor changes while an old picture is held: stretch it.
- **Missing art**: no folder, no manifest, or bad strips: the placeholder shapes appear in the theme's palette, one warning line per missing sprite as today; no error message, no crash, and the theme stays chosen. `fx_ambient` missing: no motes.

### 7.7 Settings and look

**Settings.** New first section `THEME` with three buttons side by side (below each other if narrower than `px(330)`): name, and four swatches of that theme (`obsidian`, `gold`, `cyan`, `ivory`). The active one has a `cyan` edge and a check mark. Reachable by keyboard.

- A click requests the theme and saves at once: a copy of `session().config()` with only `theme` changed goes to `save_config`. Unsaved changes in the draft stay unsaved and are not lost: set `draft_.theme` as well.
- `same_settings` ignores `theme`. Save copies `session().config().theme` into the draft, as it does with `last_workspace`.
- Saving fails: the theme still applies until the app closes, and the error stands under the buttons as `Theme not saved: <error>`. In demo mode it applies and no error is shown.
- After a start with `--theme`, the buttons show the theme in use; a click saves as usual. Save does not write the theme of the command line.
- Shown in all offices alike, because there is one setting.

**UI shapes.** Sizes, paddings, hit areas, fonts and texts are the same in all themes.

| | Nexus | Nerazim | Tal'darim |
|---|---|---|---|
| Corners (`draw_cut_rect`, all call sites) | as today | `crescent` | `barbed` |
| Lines | 1 px | 1 px, alpha 0.7 | 2 px on panels and main buttons, else 1 px |
| Panel accents | two gold corners | gold arc on the upper right; a second, thinner arc 4 px inside | short barb of 6 px on both upper corners, outwards along the edge, inside the panel's rectangle |
| Tabs | both upper corners cut | left corner sharp, right one round | both cut steeper: `cut` wide, `1.5 * cut` high |
| Section heading | text, fading line | small crescent, text, line that fades and thins | text between two blades; full line with a notch at the end |
| Main button | `gold` face | `gold` face, crescent shine at the left | `gold` face, 5 px barbs left and right inside the rectangle |
| Icon (64x64) | as today | open crescent in `gold`, `cyan` spark in its opening | three upright blades in `navy` with `gold` edges, middle gap in `cyan` |

`decorate_panel` paints what lies outside `corner_path` in `void_blue`; use the same path for mask and line. With `nexus`, every draw call has the arguments it has today.

**Effects on the floor.** Same timing, places and meaning; only the drawing differs. `kWarpInMs`, `kWarpOutMs` and the message time of 1.2 s stay.

| | Nerazim | Tal'darim |
|---|---|---|
| Office arrives | field: three open arcs that close; column: a round body of dark smoke with an uneven `cyan` light inside. Strands of `violet` and `cyan` wind up round it as helices, the far half behind the body and the core, the near half in front. The foot stands still and flares into wisps and a pool of light; the top fades out; flash: soft, 60 % | field: square rings that lock in 45° steps; column: three hard red shafts; flash: full, with 16 embers |
| Office leaves | sinks into smoke: smoke and strands run down, the column gets lower and narrower, and the three arcs break into pieces | shafts slam shut from outside to inside |
| Active outline, selection, hover | line with gaps that wander slowly | line with a spike at each corner, 8 px |
| Message | head is a crescent, trail wavers ±4 px and thins out | head is a spearhead, straight dashes; short flash on arrival |
| Motes | `fx_ambient` after the ground, below all furniture, alpha ≤ 0.25 | after the furniture, additive, alpha ≤ 0.6; not inside a glyph's or label's box |
| Provider outline | in both: a `void_blue` line, 1.5 px wider on each side, under the coloured one | |

The Nerazim warp is drawn in code, from `warp_ms` and fixed hashes only. It takes about 900 quads per office while a warp runs, on top of the budget below, and none outside a warp. Its smoke is one 128x128 texture made at start.

**Performance.** 60 fps with four offices, all desks full. Budget of a theme over `nexus`: 1.0 ms per frame on the UI thread, 300 more quads per office, 80 MB of video memory for a loaded theme, 160 MB during a switch. No frame longer than 50 ms during a switch. Motes stop when zoom < 0.35.

### 7.8 Packaging

`scripts/package_release.py`: optional `--themes DIR`. Its files go to `assets/themes/<relative path>` in the zip, in the same sorted order and with the same fixed metadata. `package_release(exe, assets_dir, readme, out_dir, themes_dir=None)`. Without it the result is the same bytes as today.
Errors, exit code as for the other inputs: `themes folder not found: <dir>`, `themes folder has no files: <dir>`; the check that the output folder holds no input covers it. `release.yml`: append `--themes assets/themes` **after** `--out dist`; `tests/release` demands the present order before it. `packaging/README.txt`: name `assets/themes` in "Assets" and add that a theme without its art shows simple shapes.

## 8. Tests (`t5`)

| File | Seam |
|---|---|
| `tests/test_theme_model.cpp` (new) | 7.2: ids, names, folders, palettes (literal table of section 2), `set_active_theme` seen through `palette::gold` and `chrome::strip`, `corner_path`, contrast |
| `tests/test_theme_effects.cpp` (new) | 7.5 |
| `tests/test_app_args.cpp`, `tests/test_config.cpp`, `tests/test_chrome.cpp` | 7.4, 7.1; `test_chrome` passes unchanged with the `nexus` palette |
| `tests/art/test_theme_data.py` (new, `unittest`, no Blender) | 4.1, 4.2: `spec.use`, palettes against the literal table, folders, timing, errors |
| `tests/release/test_package_release.py` | 7.8 |
| `tests/nexus-themes-smoke.md` (new) | the manual checks of section 9 marked inspect |

A test that changes the active theme sets it back to `nexus`. CTest finds `tests/test_*.cpp` by itself. The art test is run by hand; it is not part of CI.

## 9. Done checks

`CMAKE` is the program named in `AGENTS.md`. Shots go to `build/t1-core/shots/` (create it). `NX` = `build/t1-core/Release/nexus.exe`.

**Pipeline (`t2`)**

| # | Check | Expected | Kind |
|---|---|---|---|
| P1 | `cd assets/floor && sha256sum * \| sha256sum` (Git Bash) | starts with `f09f74a70bf2f11219624d0078e9bef6b67647d8a40874b4602ede7955a5a144` | automated |
| P2 | `python art/validate.py` | exit 0, `39 strips read, 0 problems, 4.20 MB` | automated |
| P3 | comparison of 4.6 | five equal PNG files | automated |
| P4 | `python art/validate.py --theme foo` | exit 2, `--theme: no theme called 'foo'` | automated |
| P5 | `python art/build.py --theme nerazim --draft --only tile,desk`, and the same with `taldarim` at the same time | both exit 0; under `assets/` only `themes/<id>/` is new | automated |
| P6 | `python art/build.py --draft` | exit 2 | automated |
| P7 | `python -m unittest discover -s tests/art -v` | all pass | automated |
| P8 | `art/preview/<id>/*.png` | eight images, background in the theme's `void` | inspect |

**Art (`t3` with ID = `nerazim`, `t4` with ID = `taldarim`)**

| # | Check | Expected | Kind |
|---|---|---|---|
| A1 | `python art/build.py --theme ID` | exit 0, below 15 minutes | automated |
| A2 | `python art/validate.py --theme ID` | exit 0, `40 strips read, 0 problems`, below 12 MB | automated |
| A3 | P1 again | same hash | automated |
| A4 | `silhouettes.png` | each role named correctly from the shape alone, by its key in 5.3 or 6.3 | inspect |
| A5 | `states.png` | five states told apart at a glance; eyes in every frame except one blink; motion as in 5.4 or 6.4 | inspect |
| A6 | `states.png`, `work` rows | the role's action can be named | inspect |
| A7 | `compare.png` | no sprite is the default one with other colours | inspect |
| A8 | `contact_environment.png`, `floor_mock.png` | shapes of 5.1 or 6.1; value ladder; no seams in floor and walls, wall mirrored too | inspect |
| A9 | `contact_fringe.png` | no dark or light fringe, no cut halo | inspect |
| A10 | Tal'darim: `error` beside `idle` and `work`. Nerazim: `done` beside `work` | error: yellow and no red light. Done: chartreuse, clearly not the energy | inspect |
| A11 | originality rule of section 1 | nothing resembles a unit, building or emblem | inspect |

**App and core (`t6`), tests (`t5`)**

| # | Check | Expected | Kind |
|---|---|---|---|
| C1 | `CMAKE --build build/t1-core --config Release -- -m -v:m -nologo` | no error, no new warning | automated |
| C2 | `ctest --test-dir build/t1-core -C Release --output-on-failure` | all pass | automated |
| C3 | `theme_or_default("nerazim")`, `("")`, `("NEXUS")`, `("zerg")` | nerazim, nexus, nexus, nexus | automated |
| C4 | `theme_folder(taldarim)`, `(nexus)`, as generic string | `themes/taldarim`, `floor` | automated |
| C5 | config `{"theme":"taldarim"}`; `{}`; `{"theme":7}`; `{"theme":"future"}` | taldarim; nexus; nexus; `future`, and still `future` after save and load | automated |
| C6 | `corner_path(cut, {0,0}, {100,40}, 8)` | `(8,0) (100,0) (100,32) (92,40) (0,40) (0,8)` | automated |
| C7 | `corner_path` for `crescent` and `barbed`, same rectangle; `cut` 100; `cut` 0; empty rectangle | 16 and 8 points, inside, clockwise, convex; no NaN | automated |
| C8 | contrast in all three palettes: on strip, tab, hover, navy `ivory` ≥ 7, `gold` ≥ 4.5, `ivory_shade` ≥ 4.5; `gold_deep` on strip ≥ 3; `void_blue` on `gold` ≥ 4.5; `ivory` on `danger_fill` ≥ 4.5; `cyan`, `success`, `error` on obsidian and strip ≥ 4.5. Provider colours on navy ≥ 3 | true | automated |
| C9 | new themes: CIE76 distance of each pair of cyan, gold, success, error | ≥ 40 | automated |
| C10 | rows of 7.4 | as listed | automated |
| C11 | `reveal_cell` at 0, 450, 900 for all themes and cells; `ambient_motes` twice with equal input | rules of 7.5 | automated |
| C12 | before any change build the app and take `NX --demo --screenshot build/t1-core/shots/before.png --frames 600`, also with `--offices 4 --frames 900`; repeat afterwards with and without `--theme nexus` | equal pixels. First make sure that two runs of the old program are equal; if not, compare only what is stable and say so | automated |
| C13 | `NX --demo --theme ID --screenshot build/t1-core/shots/ID.png --frames 600`, for both themes, also `--offices 4 --frames 900` | exit 0; art, UI and text in the theme; states and provider marks readable | inspect |
| C14 | `NX --demo --switch-from nexus --theme ID --screenshot F --frames N` with N = 61, 88, 120, for both; and from `taldarim` to `nexus` | 61: UI new, floor old; 88: half revealed; 120: new only, no trace of the old | inspect |
| C15 | `NX --demo --theme nerazim --screenshot ...` with a copy of `NX` beside an `assets` folder that has only `floor` | exit 0, placeholder shapes in Nerazim colours, warnings, no crash | automated (exit), inspect (picture) |
| C16 | time of C13 with four offices against `nexus` | at most 1.25 times | automated |
| C17 | live, with your own instance started with `LOCALAPPDATA` set to an empty scratch folder, so that the user's settings are not touched (and once with `--demo`): switch five times fast, during a warp, with a long chat open; close by process id | no stall, no wrong colours left, sprites right; title bar and icon follow | inspect |
| C18 | same: change "Agents at once" without saving, click a theme, restart | theme kept; the limit was not saved; before the restart the draft still showed it | inspect |
| C19 | `rg -n "0x[0-9A-Fa-f]{6}\b" src/app` | only `palette.h`, `theme_model.cpp`, brand colours, and the `nexus` placeholders in `sprite_store.cpp` | automated |
| C20 | `python -m unittest discover -s tests/release` | all pass, with new cases for `--themes`: present, absent, missing folder, empty folder | automated |

## 10. Assumptions

1. Fonts are the same in all themes.
2. A theme button saves by itself, without the Save button, because "applies at once" would otherwise need an undo.
3. Loading works in slices on the UI thread. A second thread would need a second OpenGL context for little gain.
4. During a switch the floor picture stands still for up to 1.5 s, while the rest of the app works.
5. `error` is yellow in the whole Tal'darim UI. `waiting` is copper there and has the hourglass shape.
6. The extra provider colour `7BD88F` is near the energy of Nerazim (distance 22). Labels tell them apart; brand colours are not changed per theme.
7. An unknown theme in the config is kept, so that an older version does not erase the choice of a newer one.
8. Sprites are committed as PNG like the default, up to 12 MB per theme.

**Out of scope**: sound, theme per office, user-made themes, light themes, high-density sprites, other facing directions, renaming of tokens, changes to the default art, new CI jobs, a rebuild of `build/Release`.

## 11. Questions for the user

None blocks the work.

1. **Yellow for errors in Tal'darim?** Recommended: yes. Red is the energy there, so a red error would be lost.
