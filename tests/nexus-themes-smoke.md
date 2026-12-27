# Nexus themes manual smoke checklist

Run on Windows against the checks in `docs/design/themes.md` §9 that are marked
inspect: P8, A4–A11, C13–C15, C17 and C18. `NX` is
`build/t1-core/Release/nexus.exe`. Save shots in `build/t1-core/shots/` under a
distinct name each. For live checks, start your own instance with
`LOCALAPPDATA` set to an empty scratch folder, so that no real settings change.
Record the build, display size and scale with each result. Close only the
instances you started, by process ID.

## Screenshots

- [ ] **C13, one office.** `NX --demo --theme ID --screenshot F --frames 600`
  for `nerazim` and `taldarim`. Exit code 0. Art, panels and text are in the
  theme. Text is readable and provider marks stand out from the desks.
- [ ] **C13, four offices.** The same with `--offices 4 --frames 900`. Four
  separate floors with readable signs, and a clear outline on the active one.
- [ ] **C13, default.** The same two shots with `--theme nexus`. They look as
  before the change. (The pixel comparison is C12.)
- [ ] **C14.** `NX --demo --switch-from A --theme B --screenshot F --frames N`
  for `nexus` to `nerazim`, `nexus` to `taldarim`, and `taldarim` to `nexus`.

  | Frames | Expected |
  | --- | --- |
  | 61 | UI in the new theme, floor still the old one |
  | 88 | Floor half revealed: smoke going up from the bottom to Nerazim, shards falling from the centre to Tal'darim, left to right to Nexus |
  | 120 | New theme only, no trace of the old one |

- [ ] **C15.** Copy `NX` into a scratch folder beside an `assets` folder that
  holds only `floor`. Run it with `--demo --theme nerazim --screenshot F`, then
  with `taldarim`. Exit code 0, simple shapes in the colours of the theme,
  warnings for the missing sprites, no error message.

## Each theme, live

Start `NX --demo --theme ID` and repeat the list for `nerazim` and `taldarim`.

- [ ] **States.** Watch the run until agents have shown `idle`, `work`, `talk`,
  `done` and `error`. Each reads at a glance, by shape as well as colour. If the
  demo does not show one of them, use `art/preview/<id>/states.png` and say so.
- [ ] **Energy is not a state.** Tal'darim: an error is yellow and the red light
  goes out. Nerazim: done is chartreuse, clearly not the blue-green energy.
- [ ] **Floor.** Office arrival and departure, messages, selection, hover and
  floating particles have the theme's shapes. Particles never cover a glyph or
  label, and stop when zoomed far out.
- [ ] **Settings.** THEME is the first section: three buttons with name and four
  swatches, the active one with an edge and a check mark. Reach and press them
  by keyboard. Make the panel narrow: the buttons stand below each other.
- [ ] **Chat.** Headings, code, links, tool lines, composer and notices.
- [ ] **Code editor.** Text, comments, selection, gutter and tabs.
- [ ] **Source control.** Additions use `success`, deletions `error`, and both
  keep their `+`, `-` and letters.
- [ ] **Terminal.** Text, cursor, selection and scroll bar.
- [ ] **Window.** Title bar, icon, tabs, main, normal and danger buttons.

## Live switching and restart

- [ ] **C17.** During a demo run with a long chat open, switch five times fast,
  once while an office arrives. Repeat without `--demo`. No stall, no crash, no
  colour of the old theme left in any panel, also in older chat messages. Title
  bar and icon follow. Labels, bubbles and clicks work during the switch.
- [ ] **C18.** Without `--demo`: change `Agents at once` but do not save, then
  click a theme. The draft still shows the new number. Close and restart: the
  theme is kept, the number is the old one.
- [ ] **Command line.** Restart with `--theme` naming another theme. Its button
  is active. Press Save after another change, then restart without `--theme`:
  the theme clicked before is back.
- [ ] **Saving fails.** Make `config.json` in the scratch folder read-only or
  lock it, then click a theme. It applies, and `Theme not saved: <error>` stands
  under the buttons. With `--demo` there is no such text.

## Art previews

Open the images in `art/preview/<id>/` for both themes.

- [ ] **P8.** Eight images, background in the theme's `void`.
- [ ] **A4.** `silhouettes.png`: name each role by its shape alone.
- [ ] **A5, A6.** `states.png`: five states told apart at a glance, eyes in every
  frame except one blink, and the action of each role in `work` can be named.
- [ ] **A7.** `compare.png`: no sprite is the default with other colours.
- [ ] **A8.** `contact_environment.png`, `floor_mock.png`: no seams in floor and
  walls, the mirrored wall too. Shapes as in §5.1 and §6.1.
- [ ] **A9.** `contact_fringe.png`: no dark or light fringe, no cut halo.
- [ ] **A10.** Tal'darim `error` beside `idle` and `work`; Nerazim `done` beside
  `work`: as under "Energy is not a state".
- [ ] **A11.** Nothing resembles a unit, building, emblem or glyph of an existing
  game.
