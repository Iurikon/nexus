# Nexus account usage and provider marks: manual desktop smoke checklist

Contract: `docs/design/provider-usage-and-marks.md`, sections 5 and 6 (V1 to V9). This list covers
what the offline tests cannot see: drawing, sizes, display scale and the real programs. The texts
and rules behind it are tested in `test_agent_windows`, `test_provider_live`,
`test_live_workspace`, `test_events` and `test_usage_store`.

Parts 1 to 3 need no account and no network. **Part 4 and the steps of part 5 marked "real" use the
real programs**; a person runs them, because they start real turns that count against the user's
own limits.

## Setup

- [ ] Build and run the tests from the repo root. All of them pass.
  ```bat
  cmake --preset msvc
  cmake --build --preset debug
  ctest --preset debug --output-on-failure
  ```
- [ ] Make a scratch folder and point the app's data there, in the shell that starts the app. The
  real settings and history stay untouched.
  ```bat
  set SMOKE=%TEMP%\nexus-usage-smoke
  mkdir "%SMOKE%\local" "%SMOKE%\work"
  set LOCALAPPDATA=%SMOKE%\local
  ```
- [ ] If the implementer reported that a logo file could not be fetched or had another hash, note
  which. That provider must then show the gem, not an invented shape.

## 1. Marks (demo mode)

- [ ] **V1, small window.** Run
  `build\Debug\nexus.exe --demo --screenshot "%SMOKE%\small.png" --size 1280x720 --frames 900`.
  Expected: every worker label with a provider shows that provider's mark between the status icon
  and the title. No mark covers an icon or a title, and no title starts under a mark.
- [ ] **V1, large window.** The same with `--size 1920x1080` and `large.png`. Same result.
- [ ] **V1, crowded labels.** In both pictures find the narrowest labels. Expected: a label too
  narrow for icon, mark and padding has no mark; labels overlap no more than before the change.
- [ ] A worker that has no provider yet shows no mark on the floor.
- [ ] **V2.** Put the three marks at 12, 14, 16, 28 and 42 px next to the three SVG files named in
  the header of `src/app/provider_marks_font.h`. Expected: each is recognisable, stands upright
  and is not mirrored; Claude, OpenAI and DeepSeek are not swapped; the OpenAI mark has its holes
  at 12 px.
- [ ] **V3.** Start `nexus.exe --demo` at a display scale of 100%, then 150%, then 200%. Then change
  the scale while it runs, or drag the window to a screen with another scale. Expected: the marks
  are sharp each time, have the size of the text next to them and are never boxes or blank.
- [ ] **V8.** In a scratch copy of the repo, run `src/app/make_provider_marks.py --skip-missing`
  with a folder of SVG files that lacks `claude.svg`, then build. Start `nexus.exe --demo`.
  Expected: Claude shows the gem in every place of part 2, never a blank space; OpenAI and DeepSeek
  show their marks. Delete the copy. The header without the Claude glyph is not committed.

## 2. Every place that shows a mark

Use the demo, then settings with one more provider of another id, for example `acme`.

- [ ] **V5.** Check each place. Expected: the mark of the right provider, a gem for `acme`, and the
  name still in text wherever it was before. Hovering gives the provider's name.
  - [ ] floor label
  - [ ] task list, left of the provider name
  - [ ] agent details
  - [ ] rows of the Providers panel
  - [ ] lead selectors, open and closed
  - [ ] provider settings
  - [ ] report version rows
  - [ ] agent filter rows in Activity
  - [ ] badges in Activity and Subagents
- [ ] Hover a floor label and wait. Expected: the last line of the tooltip is for example
  `Provider: Claude`. This also works on labels that are not cut off.
- [ ] **V4.** Bring one worker to `Skipped` and one to `Cancelled` (stop a run with waiting tasks).
  Expected: their marks are dimmed on the floor and in the task list; the others are not.

## 3. Usage panel with prepared data

Close the app before each change of a file. Set every provider's program path to one that does not
exist, so that nothing real is started and no balance is requested.

- [ ] Write `%SMOKE%\local\Nexus\account-usage.json` with the example of section 3 of the design,
  but with `observed_ms` one hour ago and `resets_ms` one hour from now, both in Unix milliseconds
  (PowerShell: `[DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds()`). Start the app. Expected under
  Claude: `Account usage`, `5-hour limit` with `25.0% used`, `Weekly limit` with `60.0% used`, each
  with `Stale · <date and time>`. The bars are at half opacity.
- [ ] Set `used_percent` to `112` and start again. Expected: `112.0% used`; the bar is full, in the
  error colour and does not leave its frame.
- [ ] Set `resets_ms` to one minute ago. Expected: the percentage stays, with
  `Awaiting reset update`.
- [ ] Remove `used_percent` from the first window. Expected: `Usage unavailable` and no bar.
- [ ] Remove the first window. Expected: one line `Short-window usage unavailable`; the weekly
  meter is unchanged.
- [ ] Delete the file. Expected: one message for each provider and no empty meters. No text
  appears twice.
- [ ] Look at Codex. Expected: `Codex is not available`, once.
- [ ] Set `api_key_env` of `claude` to any variable name. Expected: only
  `Account usage is not available for this provider`.
- [ ] Disable a provider. Expected: `Disabled in settings` and nothing about usage.
- [ ] Make the panel narrow. Expected: long messages wrap and stay readable.

## 4. Real programs (a person, with their own accounts)

- [ ] **V6, Codex.** Start the app with the normal data folder and send no prompt. Expected: after a
  few seconds Codex shows its limits. They agree with `/status` in the Codex program, apart from
  rounding.
- [ ] **V6, Codex over time.** Leave the app idle for 11 minutes. Expected: the time after `Updated`
  has moved on; the values are not left on `Stale`.
- [ ] **V6, Claude.** Send one short prompt with Claude while its real use is above 0%. Expected:
  meters appear. For the 5-hour and the weekly limit, write down the percentage in the app and the
  one that `/usage` in Claude Code shows at the same time. They agree, apart from rounding and use
  in between. Report a failure, with both numbers of both limits, if:
  - the app's number is about 100 times **too large**: Claude sent a percentage where section 8
    assumes a fraction, for example 2.5 for 2.5%, shown as `250.0% used` with a full bar;
  - the app's number is about 100 times **too small**;
  - the app shows `Usage unavailable` although `/usage` has a number: a percentage above 10 that is
    read as a fraction is refused.
- [ ] **V6, restart.** Close the app and start it again. Expected: Claude shows the same values at
  once, with `Stale` and the old time.
- [ ] Save a setting that has nothing to do with accounts, such as "Agents at once". Expected:
  Claude's values stay.
- [ ] **V7.** Open `%LOCALAPPDATA%\Nexus\account-usage.json`. Expected: only the keys `schema`,
  `accounts`, `provider`, `windows`, `id`, `used_percent`, `resets_ms`, `observed_ms`. No name,
  mail address, account id, path, key or DeepSeek entry.

## 5. Model and reasoning level of each agent (V9)

The texts: a value the provider reported stands alone, for example `claude-haiku-5-5`. A value from
the settings reads `sonnet (configured)`. `Provider default` means that nothing is set and nothing
was reported. `Unknown` means that the turn has told nothing yet.

- [ ] **V9, every place.** Start `nexus.exe --demo`. Expected: `demo-<provider>` and `medium` in
  each place, for an agent and its own provider:
  - [ ] agent details: rows `Model` and `Reasoning` after `Provider`
  - [ ] Subagents: `<model> · <reasoning>` under the badge
  - [ ] floor label tooltip: `Model: ...` and `Reasoning: ...` after the provider line
  - [ ] badge tooltip and badge popup, in Subagents and in Activity: the same two lines
- [ ] Make Subagents and the agent details narrow. Expected: a long model name covers nothing else.
- [ ] **Real, Claude.** Set the model to an alias such as `sonnet` and the effort to `high`, then
  send a short prompt. Expected: first `sonnet (configured)`, then the full model name without
  `(configured)`. Reasoning stays `high (configured)`.
- [ ] **Real, Codex.** Clear model and effort, then send a short prompt. Expected: the model and
  level that Codex uses, without `(configured)`. They agree with `/status` in the Codex program.
- [ ] **Real, settings during a run.** Change model and effort while a run is active. Expected: its
  agents keep their values. The next run has the new ones.
- [ ] **Activity.** After a real run in which one agent had turns with different models, look at its
  badges in Activity. Expected: each row shows the model of its own turn.
- [ ] **Real, move.** Let an agent move to another provider. Expected: mark, model and level change
  together; until the new provider names its model both read `Unknown`. The old model is never
  shown beside the new mark.
- [ ] **V9, old run.** Open a finished run from history, also after a restart. Expected: the values
  of that run, not those of the present settings. Then open a run saved before this change.
  Expected: it opens normally and shows `Unknown` for both.

## Cleanup

- [ ] Delete `%SMOKE%` and restore the display scale.
