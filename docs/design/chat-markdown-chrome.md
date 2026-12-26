# Chats, markdown, chrome, models and permissions

For the test-writer, the core builder (`src/core`) and the UI builder (`src/app`).
Everything not named here stays as `nexus.md`, `nexus-live-workspace.md` and
`provider-usage-and-marks.md` say. Section 8 lists the old rules this replaces.

**[V]** means: the builder verifies this against the installed CLI before relying on it.
What was looked at for this design (Claude CLI 2.1.358, codex-cli 0.180.0-alpha.5.1) is in
section 11. No provider was called.

---

## 1. Continuing a chat (core, then UI)

### 1.1 Storage: linked runs

A **chat** is a chain of runs. Every submission still creates its own run folder and log.
A continuing run names its predecessor in `run_started`. Nothing is appended to an old log.

Turn ids restart with each engine, so they are unique only within a run. Each run keeps its
own `RunState`; states are never merged. Anything the UI keys by turn, entry or agent must
also include `RunState::id`.

```cpp
// events.h
struct Event    { /* ... */ std::string parent;                         // run_started only
                  std::map<std::string, ModelInfo> models; };           // run_started, section 4
struct RunState { /* ... */ std::string id, parent;                     // id is set by Session
                  std::map<std::string, ModelInfo> configured_models; };

// engine.h
struct RunRequest {
  std::string prompt;
  std::filesystem::path workspace;
  std::string lead_provider, lead_session;
  std::string parent;                      // run id, empty for a new chat
  std::string context;                     // earlier exchanges, for a session that has none
  std::string resume_note;                 // what a resumed session may not know
  std::map<std::string, ModelInfo> models; // section 4
};

// turn.h
struct TurnEvent { /* ... */ bool session_lost = false; };  // finished: the CLI has no such session

// session.h
struct SubmitRequest { /* ... */ bool fresh_session = false; };  // continue by replay
struct RunInfo {
  std::string id;                          // newest run of the chat
  std::string prompt;                      // first line of the FIRST prompt: the title
  std::string latest_prompt;               // first line of the newest prompt
  std::string workspace;
  std::int64_t started_ms = 0;             // of the newest run
  RunStatus status = RunStatus::idle;      // of the newest run
  int runs = 1;
};
enum class ContinueMode { none, resume, replay };
struct Continuation {
  ContinueMode mode = ContinueMode::none;
  std::string title, workspace, provider;  // provider that will lead
  std::string reason;                      // none: why not. replay: why the session is not used
};
class Session {
  /* ... */
  Continuation continuation() const;       // of the chat that run() shows
  bool can_continue() const;               // continuation().mode != none
  bool new_chat(std::string& error);
  const std::vector<std::shared_ptr<const RunState>>& earlier_runs() const;  // oldest first
  const std::string& target_workspace() const;  // where the next submission will run
};
```

JSON of `run_started`: optional `"parent":"<run id>"` and `"models":{"claude":{...}}` (the
object of a `model` event). Both are left out when empty. Old logs have neither: they load as
chats of one run.

**Chains.** A run is a *head* if no other readable run names it as parent. There is one
history entry per head, sorted by the head's start, newest first. If two runs name the same
parent (two copies of the app), both chats show the shared beginning. Following parents stops
at an invalid id, a missing or unreadable log, a run already visited, or 50 runs. If it
stopped at anything but an empty parent, the overview says `Earlier messages are not available`.

`open_run(id)` opens the newest chat containing `id`; `run()` is its head and
`earlier_runs()` the rest. Errors stay `A run is active` and `Run not found`.
`new_chat` fails with `A run is active` while busy; otherwise `run()` becomes an idle
`RunState` and `earlier_runs()` is empty. When a run starts, `earlier_runs()` is the chain up to its parent.

### 1.2 What continues

**The shown chat continues.** The conversation comes from the head's own log or live state:
lead provider, lead session, workspace. There is no separate "last conversation" any more.

Checked in this order:

| Case | Result |
|---|---|
| Demo, busy, or no chat shown | `none` |
| The chat's folder does not exist | `none`: `The folder of this chat does not exist: <path>` |
| Lead provider available, session id known | `resume` |
| Session id known, but its provider is disabled, removed or unavailable | `replay` with another provider: `<label> is not available. <other> gets the earlier messages as text.` |
| No session id (ended before the provider gave one; old log) | `replay`: `The provider session was not saved. The earlier messages are sent as text.` |
| No provider available | `none`: `No provider is available` |

- Done, failed, cancelled and interrupted runs follow the same table.
- A different selected workspace does not matter. The run uses the chat's folder; the
  selected workspace and `last_workspace` do not change. `workspace()` returns the run's
  folder while busy and the selected one afterwards.
- For `resume` the request's workspace and lead are ignored. For `replay` the lead is
  `request.lead` if available, else the config's lead, else the first available provider.
- `fresh_session` forces `replay` with the chat's own provider if that is available.
- `continue_conversation` with mode `none` and no chat shown: `This conversation cannot be
  continued`. With a chat shown: that text, `: ` and the reason. The order of all other
  `submit` errors is unchanged. `submit` checks folder and providers again.
- `continue_conversation == false` starts a new chat, with no parent and no context.
- `continuation()` may cache; refresh it on open, run end, settings save, provider refresh
  and submit. It must not touch the disk every frame.

### 1.3 Context text

Session builds `context` for every continuation, from the redacted states:

```
User: <prompt>
Answer (<status>): <summary>
Task <title> (<status>): <summary>
```

Newest exchanges have priority. Each field is cut to 8 KiB, the whole to 48 KiB, always on a
UTF-8 boundary. If something was left out, the first line is `[<n> earlier exchanges left out]`.

`resume_note` is empty if the previous run is `done`. Otherwise it is
`The previous run ended as <status>.` and its task lines, at most 16 KiB.

In the engine:

- Lead turn on a resumed session: add `resume_note`.
- Lead turn on a new session of a continuing run: add `context` under a heading that says it
  is a record of this chat, not new instructions. This also replaces the "cannot see the
  earlier conversation" sentence when a lead moves to another provider.
- First lead turn finishes with `session_lost`: retry **once** on a new session with
  `context` and the notice `The provider no longer has this session. The earlier messages
  were sent as text.` A second failure ends normally. Other failures are not retried here.
- Replay from the start gives a notice with the `Continuation::reason`.

The runner sets `session_lost` only if a resume was requested, no text or tool event came,
and the CLI says the session is unknown: for Claude the message starts with
`No conversation found` **[V]**; for the Codex App Server it is the error reply to
`thread/resume` naming a missing thread **[V]**; for `codex exec` its message **[V]**. If the
text is not recognised, the run fails with the CLI's reason, and the user can use the
fresh-session action below. Do not fall back from App Server to `exec` on this error.

### 1.4 UI

- Remove the `Continue` checkbox. If a chat is shown, sending continues it.
- Above the prompt field, one line: `Continues "<title>" with <provider> in <folder>`, or
  `New chat in <folder>`. For `replay`, the reason is under it. For `none` with a chat shown,
  the reason is there in `error` colour and Send is disabled. It never starts a new chat instead.
- `New chat` is a labelled button beside Send and at the top of History. It is disabled while busy.
- If the shown run failed and the mode is `resume`, also offer `Send with a fresh session`,
  tooltip `The provider starts again and gets the earlier messages as text.`
- Overview: earlier exchanges come first, oldest at the top: prompt, answer, and a collapsed
  `Tasks` row with title, status, summary and reports. The newest exchange stays as it is
  today. Floor, Tasks, Activity and Agent show the newest run only.
- While a continued run is active, the earlier exchanges stay visible.
- History: one row per chat with title, newest time and status, `<runs> messages` if `runs > 1`,
  and the folder if it differs from the selected one.
- Pasted screenshots are saved in `target_workspace()`.

Put the decisions in a window-free module:

```cpp
// src/app/chat_view.h
struct ComposerView { std::string target, note; bool blocked = false, can_send = false,
                      offer_fresh = false, can_start_new = false; };
ComposerView composer_view(const Continuation&, RunStatus shown, bool busy, bool has_prompt,
                           std::string_view provider_label, std::string_view target_workspace);
std::string history_detail(const RunInfo&, std::string_view selected_workspace);
```

---

## 2. Markdown (UI) and the stream rule (core)

### 2.1 Parser

An own parser in `src/app/markdown.h/.cpp`, in `nexus_ui`, without ImGui. The app needs a
bounded subset, tolerant streaming and flat spans; a vendored CommonMark library would add a
dependency and still need adapters for all three.

```cpp
namespace nexus::app::markdown {
enum Style : std::uint8_t { plain = 0, bold = 1, italic = 2, strike = 4, code = 8 };
struct Span {
  std::string text;                        // never contains a newline
  std::uint8_t style = plain;
  std::string link;                        // destination as written; empty: no link
  bool line_break = false;                 // a hard break; text is empty
};
enum class BlockKind { paragraph, heading, code, quote, list, item, rule, table };
enum class Align { none, left, centre, right };
struct Block {
  BlockKind kind = BlockKind::paragraph;
  int level = 0;                           // heading 1 to 6; ordered list: first number
  bool ordered = false;
  std::optional<bool> checked;             // task item
  std::vector<Span> spans;                 // paragraph, heading
  std::string text, language;              // code; text has \n endings, no last newline
  bool closed = true;                      // false: fence still open at the end
  std::vector<Block> children;             // quote, list (items), item
  std::vector<Align> align;                // table: one per column
  std::vector<std::vector<std::vector<Span>>> rows;   // table, header first
};
struct Document { std::vector<Block> blocks; bool truncated = false; };

inline constexpr std::size_t kMaxBytes = 64 * 1024, kMaxBlocks = 4096;
inline constexpr int kMaxDepth = 8, kMaxColumns = 16;
Document parse(std::string_view text);     // never throws on bad input

bool openable_link(std::string_view url);
bool whole_json(std::string_view text);    // the trimmed text is one JSON object or array

enum class TokenKind { plain, keyword, string, number, comment, added, removed, hunk };
struct Token { std::size_t begin = 0, end = 0; TokenKind kind = TokenKind::plain; };
std::vector<Token> highlight(std::string_view language, std::string_view code);

class Cache {                              // parses again only if the text changed
 public:
  std::shared_ptr<const Document> get(std::string_view key, std::string_view text);
  std::size_t parses() const;
  void clear();
};
}
```

**Block rules**

- `\r\n` and `\r` count as `\n`. A tab in indentation goes to the next multiple of 4.
  Invalid UTF-8 bytes become U+FFFD; NUL too.
- Headings: `#` to `######` followed by a space or line end; closing `#` are removed. Setext
  headings are not supported, but `---` after a paragraph is a rule.
- Rule: three or more `-`, `*` or `_`, spaces allowed.
- Fence: three or more backticks or tildes, indented up to 3; closed by the same character,
  at least as many. The language is the first word of the info string, in lower case.
  An open fence runs to the end with `closed = false`.
- Indented code: 4 columns, after a blank line or at the start, not inside a paragraph.
- Lists: `-`, `*`, `+`, `1.` or `1)` and a space. A child is indented to the parent's
  content. `[ ]`, `[x]`, `[X]` make a task item. Another marker type starts a new list.
- Quote: `>` per level; a following plain line continues the paragraph.
- Table: a line with `|`, then a delimiter row with the same number of cells. Short rows are
  filled, extra cells dropped, `\|` is a bar. Over 16 columns it is a paragraph.
- Below depth 8, text becomes paragraphs of the deepest block. Over `kMaxBlocks` or
  `kMaxBytes`, the rest is one plain paragraph or cut on a UTF-8 boundary, with `truncated`.

**Inline rules**

- Soft break: one space. Two trailing spaces or a backslash before the newline: hard break.
- `**`/`__` bold, `*`/`_` italic, `~~` strike, nesting combines the flags. `_` inside a word is
  literal (`file_name_x`). Backslash escapes ASCII punctuation. Backtick runs of equal length
  give code, with nothing parsed inside.
- An unclosed marker is literal text. This also covers text that is still streaming.
- `[text](url)`, `<https://...>` and bare `http://`/`https://` are links; trailing `.,;:!?)`
  is not part of a bare link unless the bracket is balanced.
- `![alt](url)` gives the text `[Image: alt]` with the link. Nothing is loaded.
- HTML is plain text. Entities `&amp; &lt; &gt; &quot; &#39;` are decoded, others stay.

All scans are linear or bounded: at most 32 open emphasis markers per paragraph, further ones
are literal.

`openable_link`: scheme `http` or `https` in any case, non-empty host, at most 2048 bytes, no
space, control character, backslash or user part (`@` before the path). Everything else is
shown as plain text.

**Highlighting** is by token, not grammar, for `cpp c h js ts json py python sh bash
powershell ps1 cmake rust go java cs sql yaml toml diff patch`. An unknown language gives no tokens. Tokens are
sorted and do not overlap. For diff, whole lines: `+` added, `-` removed, `@@` hunk; `+++`
and `---` are plain. Over 16 KiB of code: no highlighting.

**Cache.** Key: run id, agent, entry index or report turn, and field name. It keeps a copy of
the text and compares it, so replaced text of equal length is seen. At most 256 documents,
least recently used goes first.

### 2.2 Renderer

`src/app/markdown_view.h/.cpp`, in the `nexus` executable:

```cpp
struct MarkdownLook { std::uint32_t colour = palette::ivory; float wrap_width = 0; };  // 0: available
void draw_markdown(std::string_view key, std::string_view text, const MarkdownLook& = {});
void draw_code(std::string_view key, std::string_view text, std::string_view language = {},
               float max_height = 0);
void clear_markdown_cache();               // on scale change and when the shown chat changes
```

- Text wraps per word across spans; a word wider than the line is broken by character.
- Heading 1/2/3: `strong` font at 20/18.5/17, gold; 4 to 6: 17, ivory_shade. Bold uses
  `strong`. There is no italic font: draw italic in `violet_light`. Strike is a line at
  mid-height. Inline code: mono on void_blue with 3 px side padding.
- Code block: void_blue background, 1 px navy edge, 10 px padding, mono 15. Header row:
  language at the left, `Copy` at the right; Copy gives the exact `Block::text`. No wrapping;
  a horizontal scrollbar appears if needed. The vertical wheel goes to the parent. Above 400
  lines, draw only visible lines.
- Colours: keyword violet_light, string success, number gold, comment ivory_shade at 0.75,
  added success, removed error, hunk cyan.
- Lists indent 18 px per level. Bullets are small gems in gold_deep; tasks are drawn boxes,
  not controls. Quote: 2 px gold_deep line at the left. Rule: 1 px gold_deep at 0.55.
- Table: `BeginTable` with borders and horizontal scrolling, header in `strong`.
- Link: cyan, underlined on hover, tooltip with the full destination. A left click released
  on the same link opens it with `ShellExecuteW`. Nothing else opens one.
- Right-click on an entry: `Copy text` copies the original markdown.

**Height cache of the transcript.** An entry's height is valid for the same run id, agent,
index, text sizes (`text` and `detail`), `finished`, wrap width, display scale and expansion.
A mismatch draws the entry once to measure it. An unfinished entry is always measured. If an
entry above the view changes height, adjust the scroll by the difference unless following.
Activity uses the same skipping of entries out of sight.

### 2.3 What is markdown

| Markdown | Literal |
|---|---|
| Agent text, run summary, answers in earlier exchanges, report summary and text, message and finding bodies, task instructions | User prompts, steering text, notices, errors, status texts, titles |
| | Tool names and labels: mono, one line. Tool results: `draw_code`, no language, at most 240 px high |
| | **Permission requests**: always `draw_code`, so that nothing can be hidden by formatting |

An agent text for which `whole_json` is true is drawn as a `json` code block.

### 2.4 Hiding only the structured answer while streaming

Replaces the cut at the first `{` or backtick in `Engine::on_turn_event`.

```cpp
// src/core/nexus/payload_filter.h
class PayloadFilter {                      // one per turn and text ref
 public:
  std::string feed(std::string_view delta);  // what may be shown now
  std::string finish();                      // held text that turned out to be no payload
  bool hidden() const;
};
```

1. Outside code, `{`, optional whitespace, and a quoted **top-level key of the plan or report
   schema**, then `:`, begins the payload. The keys come from the schemas, not from a second list.
2. A fence with no language or `json` whose content begins like rule 1 is hidden from the fence on.
3. Everything else is shown at once: inline code, other fences, `{` in prose or code.
4. Only an undecided beginning is held: a partial fence line, or `{` and what follows while it
   can still match. Over 256 held bytes it is released.
5. Once hidden, the rest of that ref stays hidden.

The result must not depend on how the text is split into deltas. If `feed` returns nothing,
no event is emitted. The final `text` replaces the entry as today; a turn that ends without
one emits `finish()`. Where `held_text` is cleared today, the filters are cleared.

---

## 3. Tabs, bars and buttons (UI)

**`decorate_panel()` is not edited, and no panel loses its call.** Its frame is drawn over
the strip after everything below, as now.

### 3.1 Look

Tabs are folder tabs in the shape of the app's buttons: two cut upper corners, standing on a
navy shelf, the selected one part of the shelf with a gold upper edge.

```cpp
// src/app/chrome.h, in nexus_ui, no ImGui
namespace nexus::app::chrome {
inline constexpr std::uint32_t strip = 0x0E162C;      // void_blue with 35% navy
inline constexpr std::uint32_t tab = 0x141F3D;        // strip with 45% navy
inline constexpr std::uint32_t hover = 0x263B72;      // navy with 45% slate
inline constexpr float kCut = 7, kShelf = 2, kEdge = 1.5f;     // at 100%
float tab_cut(float width, float height, float scale);  // min(kCut*scale, width/4, height/3)
double contrast(std::uint32_t a, std::uint32_t b);      // WCAG ratio of two opaque colours
}
```

| State | Fill | Edge | Ivory text contrast |
|---|---|---|---|
| Strip | `strip` | shelf 2 px `navy` at the bottom | 15.2 |
| Normal | `tab` | none | 13.7 |
| Hover or held | `hover` | cut upper edge, `gold_deep` | 9.1 |
| Selected, panel focused | `navy` | cut upper edge, `gold`, 1.5 px | 11.8 |
| Selected, panel not focused | `navy` | cut upper edge, `gold_deep` | 11.8 |
| Keyboard focus | as its state | ImGui's cyan cursor (10.4 on the strip) | |

State is never shown by colour alone: the selected tab joins the shelf and has the upper edge.

### 3.2 Method (checked in the ImGui 1.93.1 source)

ImGui keeps drawing fills, labels and close buttons and keeps all behaviour. The app sets
style values and then paints only corners and edges on top. The geometry is of the same
frame, so nothing lags during docking or resizing.

In `apply_theme`:

- `TitleBg`, `TitleBgActive`, `TitleBgCollapsed`, `MenuBarBg` = `strip`.
- `Tab`, `TabDimmed` = `tab`; `TabHovered` = `hover`; `TabSelected`, `TabDimmedSelected` =
  `navy`, all opaque. ImGui also paints the shelf with the selected colour.
- `TabSelectedOverline` = gold, `TabDimmedSelectedOverline` = gold_deep.
- `TabRounding` 0, `TabBarBorderSize` 2, `TabBarOverlineSize` 1.5, `TabMinWidthShrink` 72.
  `ScaleAllSizes` scales them. `FramePadding` stays, so a tab is about 29 px high at 100%.

```cpp
// theme.h
bool begin_tabs(const char* id, ImGuiTabBarFlags = 0);  // paints the strip, then BeginTabBar
void end_tabs();                                        // paints the tab edges, then EndTabBar
void decorate_dock_tabs();                              // once per frame, right after DockSpace()
```

- `begin_tabs` fills the strip (available width, frame height) before `BeginTabBar` and adds
  `DrawSelectedOverline`. Use it for `command_tabs`, `agent_tabs` and `Documents`.
- `decorate_dock_tabs` goes through the dock nodes of the current context. It takes leaf nodes
  whose `HostWindow` and `TabBar` exist, whose `TabBar->CurrFrameVisible` is this frame, and
  that have neither a hidden nor a disabled tab bar. It draws into `HostWindow->DrawList`.
  This covers floating nodes too. The centre node simply has no tab bar when
  `sync_centre_flags` hides it; leave that function alone.
- For each tab with `LastFrameVisible` of this frame: x = `BarRect.Min.x + trunc(Offset -
  ScrollingAnim)` (no scrolling for leading and trailing tabs), width = `Width`, y =
  `BarRect.Min.y + 1` to `BarRect.Max.y - TabBarBorderSize`. Clip to `BarRect`. Fill the two
  upper corner triangles with `strip`, then draw the edge along left cut, top and right cut.
- Hover comes from `HoveredId`/`ActiveId`. Selected is `VisibleTabContentsId`. Focus is
  `ImGuiTabBarFlags_IsFocused`; inner bars count as focused if their window is.

**Overflow.** Docked and small inner bars use ImGui's mixed policy: shrink to 72 px with an
ellipsis and a tooltip, then scroll buttons. `Documents` keeps scrolling and its close buttons.

**Floor menu bar.** `strip` background and a 2 px navy shelf at its bottom, so that it matches
the tab bars. Open or hovered items use `hover`. Popups stay obsidian with the gold_deep edge.

**Buttons.** `Button` = navy, `ButtonHovered` = `hover`, `ButtonActive` = slate. The existing
`Border` gives raw buttons the gold_deep edge. `cut_button` normal: navy fill, gold_deep edge
at 0.8; hover: `hover` fill, gold edge; held: slate. `main` and `danger` are unchanged. Text
buttons in panels, the editor and the terminal use `cut_button`; icon-size buttons stay raw.

**Scale.** Every length goes through `px()` or `ScaleAllSizes`. Snap edges to whole pixels.

---

## 4. Visible model and effort

**Cause.** `current_model(agent)` returns nothing if the latest turn has no `model` event.
The code proves these cases of `Unknown`: an agent without a turn (all pending ones), an agent
moved to another provider before its next turn, the moment between `turn_started` and the
first runner event, a runner that sends none, and old logs. `CliTurnRunner` does send the
configured values at once, so a *lasting* `Unknown` on a running agent **cannot be proven from
the current code**; it may come from a build older than the present changes. Two related facts:
an empty setting shows `Provider default`, and Claude never reports the effort.

**Change.** `RunRequest::models` has one entry per enabled provider with its configured model
and effort, both `*_reported = false`. The engine puts it on `run_started`; `apply` stores it
in `configured_models`.

```cpp
std::optional<ModelInfo> current_model(const AgentState&);                   // unchanged
std::optional<ModelInfo> current_model(const RunState&, const AgentState&);  // use in the UI
```

The new overload takes the agent's own value, and fills each **empty** field from
`configured_models[agent.provider]`. With neither, it returns nothing. So a running agent
shows its model from its first frame, a report replaces it field by field, and a pending agent
shows what it will use. Settings saved later do not change a run (M8 stays). The map is
redacted like `model` events. Demo runs fill it with the demo's names.

`model_text` keeps `(configured)`. All callers in `windows.cpp` and `panels.cpp` use the new
overload. `turn_model` for old entries stays as it is.

---

## 5. Model settings

```cpp
// config.h
inline constexpr int kConfigRevision = 1, kMinAutoCompact = 100'000, kMaxAutoCompact = 1'000'000;
struct ProviderConfig { /* ... */ int auto_compact_tokens = 0; };   // 0: the CLI's own rule
struct Config         { /* ... */ int revision = kConfigRevision; };
int effective_auto_compact(const ProviderConfig&);   // 1'000'000 for id "deepseek"
```

| id | model | effort | `auto_compact_tokens` |
|---|---|---|---|
| claude | `claude-opus-5-6` | `medium` | 300000 |
| codex | `gpt-6.2-sol` **[V]** | `medium` | 300000 |
| deepseek | `deepseek-flash`; the exact id of Flash V4.1 is **[V]** | `max` **[V]** | 1000000, fixed |

- Codex: `gpt-6.2-sol` occurs in the installed binary; confirm it with `model/list`, together
  with `medium` in its supported efforts. If it is not there, report it; do not pick another.
- DeepSeek: `deepseek-flash` is the id known to work with the current endpoint. Do not replace
  it with a guess. `max` is accepted by the Claude CLI; whether the service follows it is open.

**JSON.** Provider key `auto_compact_tokens`, top-level key `revision`; `schema` stays 1. Both
are always written. Allowed: 0 or 100000 to 1000000. A missing or invalid value takes the
table's default for a known id, else 0.

**Migration.** `load_config` treats a missing `revision` as 0. Below 1, it sets model, effort
and `auto_compact_tokens` of the entries with ids claude, codex and deepseek whose `kind` is
the built-in one, and sets `revision` to 1. Nothing else changes: not `enabled`, `exe`, label,
key variable, base URL, limits, order or removed providers. Session saves the result once at
start. If the file is locked or cannot be written, the values apply in memory and it tries again at the
next start. From revision 1 on, saved values are taken as they are, including empty ones. A
higher revision is kept and not migrated.

**To the child**

- Claude-kind: environment `CLAUDE_CODE_AUTO_COMPACT_WINDOW=<n>` **[V]** if n > 0, set after
  the inherited variables are stripped and **before** the early return for the native login.
  For deepseek also `CLAUDE_CODE_MAX_CONTEXT_TOKENS=1000000` **[V]**, because the CLI limits
  compaction to the context window it assumes for a model it does not know. Prefer the variable to
  `--autocompact`: an older CLI ignores it instead of failing.
- Codex: `-c model_auto_compact_token_limit=<n>` if n > 0, in the App Server arguments (before
  `app-server`) and in `codex exec` (after `--disable apps`). The account probe does not get
  it. If the model's window is smaller, Codex compacts earlier **[V]**; do not override
  `model_context_window`.

**Panel.** `Compact context at (tokens)` with the note `0 uses the CLI's own rule`. For
deepseek it shows `1,000,000 (fixed)`. `same()` compares the new field.

---

## 6. Permission requests

### 6.1 Rules for every provider

- A request that is not allowed in advance opens a card in **User prompts**, and the turn waits.
- The actions are `Allow once` and `Deny`. There is no "always".
- Deny is the result of: no answer in 5 minutes, cancel, end of the turn, closed app, lost
  child process, and any error in handling the request.
- After one request in a turn timed out, later ones in that turn are denied at once with the
  notice `No one answered an earlier request in this turn`. An absent user costs one wait.
- No permission-skipping mode or flag is ever used: not `bypassPermissions`, not `auto`, not
  Codex's `danger-full-access` or `--approve-for-me`.
- Approval applies to exactly the shown input. If it cannot be shown in full (over 16 KiB,
  control characters) or contains a known key, it is denied.
- Every denial without a question gives a visible notice: `Refused without asking: <what>:
  <why>`, once per tool and reason in a turn. A key is never part of it.

| | Allowed in advance | Asks | Always denied, with notice |
|---|---|---|---|
| Read task, Claude-kind | Read, Glob, Grep in the workspace | the same tools outside it | every other tool |
| Write task, Claude-kind | the above; Edit, Write inside the task's `paths` | reads outside the workspace; Bash if `allow_shell` is off | Edit, Write outside `paths`; other tools |
| Read task, Codex | its read-only sandbox | nothing | everything else |
| Write task, Codex | its workspace-write sandbox | a command outside the sandbox; a file change inside `paths` that needs approval | file changes outside `paths`; network, extra or lasting permissions |

**`allow_shell`** concerns Claude-kind writers only. On: commands run without asking. Off:
**each command asks**. Before, off meant no shell at all. Read tasks never get a shell.
Panel text: `Claude and DeepSeek agents may run commands without asking. Off: every command
asks.` A command allowed by the user can write outside `paths`; the card says
`Commands are not limited to the task's folders`.

Network and device paths (`\\server\...`, `\\.\...`) are denied without asking.

### 6.2 Core interface

```cpp
enum class PromptKind { command, file_change, question, read };     // name "read"

// cli_runner.h
enum class PermissionChannel { host, refuse };
std::vector<std::string> cli_arguments(const Config&, const TurnRequest&,
                                       const std::filesystem::path& schema_file,
                                       PermissionChannel = PermissionChannel::host);
enum class PermissionVerdict { allow, ask, deny };
struct PermissionCheck {
  PermissionVerdict verdict = PermissionVerdict::deny;
  std::string reason;                      // deny
  NativeApprovalOperation operation;       // ask
};
PermissionCheck check_permission(const Config&, const TurnRequest&, std::string_view tool,
                                 std::string_view input_json,
                                 const std::vector<std::string>& secrets);

// process.h, in ProcessSpec
std::function<bool()> waiting;   // called on the calling thread at least every 100 ms.
                                 // true: a person is being asked, and no timeout runs
```

`check_permission` applies the table with canonical paths, as `within_scope` does now. A
missing path for Glob or Grep means the workspace. Unknown tools and broken input are denied.
The prompt text for `read` is the tool and the full path or pattern; for `command` the exact
command, with the workspace as `cwd`.

**Timeouts.** While `waiting()` is true, idle time restarts and the total limit moves by the
time waited. The user's 5 minutes are the only clock then. Cancel still works at once.

**Several requests.** Every request has its own handle, card and deadline. Answers go only to
their own turn and request. A waiting agent keeps its slot; others go on. Its activity is
`Waiting for your permission`.

In `Engine::approval_event`, a denial because of redaction also emits the notice. In the task
prompt, replace `Nobody can answer a prompt or a permission request while you work.` with
`A request for something you may not do goes to the user, who may be away. Ask only if you
need it. A refusal is final: do not work around it, and say in your report what you could not do.`

The first-turn text for a Claude-kind writer with `allow_shell` off becomes `Each shell command
waits for the user's approval. Run only the commands you need, and say which checks you could
not run.` With `PermissionChannel::refuse` it stays as it is.

### 6.3 Claude CLI

Arguments with `host`, in this order **[V]**:

```
-p --output-format stream-json --input-format stream-json --verbose --strict-mcp-config
--permission-prompts host --permission-prompt-tool stdio --permission-mode manual
--tools Read,Glob,Grep                                     [read]
--tools Read,Glob,Grep,Edit,Write,Bash                     [write]
--allowedTools Bash                                        [write and allow_shell]
--json-schema <schema> [--model M] [--effort E] [--resume ID]
```

`manual` is used for writers too, not `acceptEdits`: edits come to the host, which allows
those inside `paths` without a card and so enforces the paths.

Expected protocol **[V]**, one JSON object per line:

- stdin, first: `{"type":"user","message":{"role":"user","content":[{"type":"text","text":"<prompt>"}]}}`
- stdout: `{"type":"control_request","request_id":"r","request":{"subtype":"can_use_tool","tool_name":"Read","input":{...}}}`
- stdin: `{"type":"control_response","response":{"subtype":"success","request_id":"r","response":{"behavior":"allow","updatedInput":<the same input>}}}`
  or `{"behavior":"deny","message":"<reason>"}` as the inner response
- stdout, `control_cancel_request` with a `request_id`: the card becomes `withdrawn`.

Keep stdin open until the `result` line, then close it. Other `control_request` subtypes get
an error response. The CLI's own tool for the JSON answer must not be blocked: if it asks,
allow `StructuredOutput`. A repeated `request_id` is denied. `ApprovalMailbox` must not know
`RpcProcess`: give it a send function, so that both providers use it.

**If the CLI does not support this.** If it rejects an option before any event, start the turn
again once with `PermissionChannel::refuse`, which gives exactly today's arguments and stdin.
Remember that for the runner's lifetime. Notice: `This Claude version cannot ask for
permission. Requests beyond the task's rights are refused.` If the options are accepted but a
request never arrives, the CLI's own denial is shown as the tool's error. In no case does the
turn wait for something that has no card.

### 6.4 Codex

**Today** the approval path exists but is off in the app: Session passes no
`NativeApprovalPolicy`, so all turns use `approvalPolicy: never`. Commands inside the sandbox run;
everything else fails without a question.

**Change**

- `Session` passes a policy that is true for write turns, so they use `on-request` with the
  user as reviewer. Read turns stay on `never`: their sandbox can already read outside the
  workspace, so no question is needed.
- A command request no longer needs `allow_shell`; the user decides. Its folder must still be
  in the workspace. The other checks of `approval_operation` stay.
- Change the comment on `NativeApprovalPolicy`: the host does not promise to enforce the task's
  limits on an approved command; the user takes that decision for that command.
- A new `item/permissions/requestApproval` is denied, because it would last longer than one action.
- `codex exec` cannot ask. A write turn there gives the notice `This Codex connection cannot
  ask for permission. Requests beyond the sandbox are refused.`
- The deadline changes from 120 to 300 seconds, in one constant for both providers.

### 6.5 Card

Agent, provider, `Read outside the workspace` / `Run a command` / `Change files`, the literal
request, folder, remaining time, `Allow once`, `Deny`. Oldest first. The tab reads
`User prompts (2)` while requests are open, and the window asks for attention once per new
card if it is not focused. It does not take keyboard focus. Neither button is the default for
Enter. The agent's row shows `Waiting for you`.

The oldest open request also stands in a floating notice over the app, near the top of the
centre, whichever tab or panel is open. It draws the same parts and shares the reply draft with
the tab. `src/app/prompt_notice.h` decides what it shows, without ImGui.

- Gold frame, `An agent needs your permission` or `An agent has a question`, and `1 of 3` when
  several wait. A newer request never replaces the one on the card; the next one follows when it
  is answered or has expired.
- Above docked and floating panels, below open menus, popups and dialogs. It never takes the
  keyboard focus by itself, cannot be moved or docked, and is not saved in the layout.
- About 560 px wide and at most about 60% of the window high. A long request scrolls inside, and
  so does everything above the buttons if it still does not fit. The buttons stay visible.
- The answer buttons work 500 ms after a request is on the screen, so that a double click on one request
  does not answer the next. The reply field works at once.
- `Later` reduces it to a strip, `2 requests wait for you` with `Show`. A new request opens the
  card again. It is hidden while the run stops, after it, and in the history.

---

## 7. File ownership

| Who | Files |
|---|---|
| Core builder | `src/core/**`: session, engine, events, config, turn, cli_runner, process, demo, new `payload_filter` |
| UI builder | `src/app/**`: new `markdown`, `markdown_view`, `chat_view`, `chrome`; panels, windows, agent_windows, theme, code_editor, terminal_view; root `CMakeLists.txt` (`markdown`, `chat_view`, `chrome` in `nexus_ui`, `markdown_view` in `nexus`) |
| Test-writer | `tests/**`, including the fakes |

`src/core` includes no ImGui. `decorate_panel()` has no diff.

## 8. Existing tests and rules that change

Unlisted expectations stay.

| Test | Change |
|---|---|
| `test_live_workspace` "Workspace selection: stale draft, history open…" (1612) | After `open_run(run_id)`: `can_continue()` true, `continuation().mode == resume`, `target_workspace()` is A, `workspace()` still B. The submit succeeds and its request has workspace A and the saved session. When idle again: `workspace()` and saved `last_workspace` are B. The restarted block stays: nothing is opened, so false |
| Same file, "Continue uses the conversation's provider and workspace with another history run shown" (1660) | New name: "Continue uses the shown chat". After `open_run(run_b)` the request has provider `codex`, workspace B, and the lead session of `run_b` |
| `test_session` S8 "goes on in the session of its lead" (608) | After the second question: history size 1, `prompt` "The first question", `latest_prompt` "The second question", `runs` 2. At the end, size 1 instead of 2. The refusal without an opened chat and the 2 calls stay |
| `test_session` 353, 381, S4, S6, S7, S8 "lead that moved" | No change. New state fields must not break S4 |
| `test_config` S1, S1a | New rows, keys and values; `show` prints the two new fields. The helper `loaded_providers` and tests of saved values write `"revision":1` |
| `test_cli_runner` environment and C7 | New variables and exact arguments. C7's old Claude lists stay as the expectation for `refuse` |
| Same file, writer told about the shell (902) | Same table; the text still contains `command` |
| `test_provider_live` A3 | A command with `allow_shell` off now opens a card. Other ineligible cases still decline, now with a notice |
| Same file, 917 and tests with a null policy | A null policy still means `never` |
| `test_events` | `read` in the prompt kind list; `parent` and `models` round trip |
| `test_live_workspace` M8, M9 | No change |

Replaced rules: `nexus.md` "can_continue", the Claude argument list and "a new session does
not know the conversation"; `nexus-live-workspace.md` "`can_continue()` requires it to match the currently
selected folder", "even with a different history run on screen", and `approvalPolicy:"never"` for write turns.

## 9. Tests

No test calls a provider or the network. Children are the fakes.

### Core

**Chats**
- **R1** Two linked runs: one history entry with first title, newest status, time, `runs` 2.
- **R2** After a restart, `open_run`, submit: `--resume <id>`, the chat's folder, `parent` in the log; `earlier_runs()` has the first exchange before and during the run.
- **R3** An old log without the new fields opens as one run and continues.
- **R4** Opening an older member opens the head. Two children of one parent give two entries.
- **R5** Missing parent, a cycle, a parent like `../x`, 51 runs: loads, ends, no other file is read.
- **R6** Missing folder: mode `none`, reason with the path, submit fails, no child starts.
- **R7** Provider disabled: `replay`, another provider without a resume id, `context` in the prompt, notice.
- **R8** No session id: the same with the own provider. Cancelled and interrupted runs with an id: `resume`, and the prompt has the `resume_note`.
- **R9** `session_lost`: exactly one retry, new session, context, notice. Lost twice: failed. Another error: no retry.
- **R10** Context limits: 8 and 48 KiB, newest first, valid UTF-8, count of omitted exchanges.
- **R11** `new_chat`: idle state, then a submit without parent, context or resume; refused while busy.
- **R12** Turn 1 exists in both runs: tokens, models, prompts and transcript stay with their run.
- **R13** `fresh_session` on a resumable chat uses its provider without a resume id.
- **R14** A key in an earlier prompt is in no file and not in `context`.

**Stream**
- **D1** Prose with inline code, a `cpp` fence and `{x}` passes unchanged.
- **D2** A plan or report object is hidden: bare, after prose, in a bare fence, in a `json` fence.
- **D3** A `json` fence and an object with other keys are shown.
- **D4** D1 to D3 give the same total for every split position and byte by byte.
- **D5** An unfinished `{ "sta` is held, then returned by `finish()`. 257 undecided bytes are released.
- **D6** In the engine: the final text replaces the entry, and no payload reaches a `text_delta`.

**Models**
- **V1** Before the first `model` event, a running agent has the configured values, unconfirmed.
- **V2** A reported model replaces only the model; the effort stays configured.
- **V3** Pending agent and changed provider: that provider's values. Old log: nothing.
- **V4** Settings saved during the run change nothing. A key in a configured name is redacted.

**Settings**
- **K1** Defaults equal the table in section 5.
- **K2** A file without `revision`: the three entries change as specified, everything else is equal, a removed provider stays removed, an entry with the other `kind` is untouched.
- **K3** Session saves the migration once. Later edits, also to empty, survive two restarts.
- **K4** Locked file: values in memory, file unchanged.
- **K5** Range: 0, 100000, 1000000 accepted; 99999, 1000001, a string give the default.
- **K6** Environment for native Claude, a Claude-kind service and deepseek, with conflicting inherited values stripped. Deepseek gets 1000000 even if 300000 is saved.
- **K7** Codex `-c` in App Server and `exec`; absent for 0 and in the probe.

**Permissions**
- **PR1** `check_permission` for each cell of the table in 6.1, including `..`, another drive, a junction out of the workspace, upper and lower case, UNC, a sibling folder with the same prefix.
- **PR2** Exact arguments for `host` and `refuse`. No argument contains `bypass`, `danger` or `dontAsk` with `host`.
- **PR3** Fake Claude asks to read outside: card with the full path, the child waits; Allow returns the same input; Deny returns a message; the turn goes on in both cases.
- **PR4** Timeout, cancel, destroyed runner, ended child: never an allow. The states are timed_out, cancelled, withdrawn.
- **PR5** After a timeout, the next request in the turn is denied at once with the notice.
- **PR6** Idle and total limits shorter than the wait do not end the turn. After the answer, both work again. Cancel during the wait ends it.
- **PR7** Two agents ask at once with the same `request_id`: two cards, answers in reverse order reach the right child.
- **PR8** A read task asking for Edit, Write or Bash is denied without a card, even if the policy allows all.
- **PR9** An Edit inside `paths` is allowed without a card; outside it is denied with a notice.
- **PR10** Bash with `allow_shell` off asks each time; the same command twice gives two cards.
- **PR11** A key in a request: denied, notice, and the key is in no event, file or reply.
- **PR12** A CLI that rejects the options: one restart with `refuse`, one notice, the next turn starts with `refuse` directly.
- **PR13** Session's own runner sends `on-request` for Codex write turns and `never` for read turns. `exec` gives its notice.
- **PR14** Malformed, repeated and unknown control requests never open a second card and never hang.

### UI (window-free)

**Markdown**
- **MD1** Headings, paragraphs, soft and hard breaks, rules.
- **MD2** Bold, italic, both, strike, code, escapes, `file_name_x`, `2 * 3 * 4`.
- **MD3** Fences with both characters, longer closing fence, language, preserved spaces and tabs, open fence.
- **MD4** Indented code, but not inside a paragraph or list text.
- **MD5** Nested lists of both types, start number, task items, several blocks in an item.
- **MD6** Nested quotes with a list and code inside.
- **MD7** Tables: alignment, short and long rows, `\|`, 17 columns, header without a delimiter row.
- **MD8** Links and bare URLs with punctuation. `openable_link` rejects `file:`, `javascript:`, `data:`, relative, user part, control characters, 2049 bytes.
- **MD9** HTML stays text. An image gives text and a link.
- **MD10** CRLF, CR and LF give equal documents. Invalid UTF-8 and NUL give valid UTF-8.
- **MD11** Every prefix of a sample with all constructs parses, and the full prefix equals the full parse.
- **MD12** 64 KiB each of `*`, `[`, `>`, `|`, backticks, nested list markers and one long line: ends within 2 s in Debug, depth at most 8, no crash.
- **MD13** `highlight`: ordered, no overlap, inside the text; diff lines; unknown language; open string and comment; 16 KiB limit.
- **MD14** Cache: the same text parses once; equal length with other content parses again; keys of two runs are separate; at most 256 documents.
- **MD15** `whole_json`: object, array, surrounding spaces; not a number, not prose with an object.

**Other**
- **CV1** `composer_view` for new chat, resume, replay, blocked, busy, empty prompt. A blocked chat never offers Send.
- **CV2** `offer_fresh` only for a failed run with `resume`. `history_detail` with 1 and 3 runs and another folder.
- **CH1** Ivory has a contrast of at least 7 on `strip`, `tab`, `hover` and navy; gold at least 4.5 on all four; gold_deep at least 3 on `strip`.
- **CH2** `tab_cut` at 100%, 150%, 200% and for a very narrow tab.
- **CH3** `model_text(current_model(run, agent))` for a pending, a starting and a reporting agent.

## 10. Manual check

At 100%, 150% and 200%:

1. The gold frame of every panel is identical to the screenshot before: corners, line, colour.
2. No black strip or plain blue rectangle: docked, floating, Command, Agent, editor and Floor menu bars.
3. Normal, hover, selected, unfocused panel and keyboard focus can be told apart. Many tabs shrink, then scroll.
4. Drag a tab to reorder, undock and dock it. Resize panels: corners stay on their tabs.
5. Floor alone shows no tab bar; opening the editor shows it; closing hides it again.
6. Buttons, disabled buttons and the editor and terminal bars match.
7. Stream an answer with all markdown forms: no jumping, no leftover text, scroll position stays. Copy code, compare. Scroll a wide block.
8. Click a link: the browser opens once. Hovering and scrolling open nothing.
9. Continue a chat from History after a restart, with another workspace selected. Then `New chat`.
10. An agent shows its model on its first frame; pending agents too.
11. With real CLIs, only with the user's agreement: allow and deny one read outside the workspace per provider, and let one time out.

## 11. Open points

**Checked without a provider call**
- Claude CLI help: `--input-format stream-json`, `--permission-prompts host|none`, mode `manual`, effort `max`, `--autocompact` (at least 100k).
- Only found as text in the Claude binary: `CLAUDE_CODE_AUTO_COMPACT_WINDOW`, `CLAUDE_CODE_MAX_CONTEXT_TOKENS`, `permission-prompt-tool`, `can_use_tool`, `claude-opus-5-6`.
- Codex: `--effort` and `--no-subagents` in the `exec` help; `model_auto_compact_token_limit` and the approval requests in its generated schema. `gpt-6.2-sol` only as text in the binary.

**For the builders to verify**
1. The control protocol in 6.3 and `--permission-prompt-tool stdio`.
2. The messages for an unknown session.
3. The effect of both compaction variables with `deepseek-flash`, and the Codex limit against the model's window.
4. `gpt-6.2-sol` with `medium`.

Points 1 to 4 need a real CLI, and partly a login. If a builder cannot run it, the report says
`not verified`; the fallbacks in 1.3 and 6.3 apply.

**For the user**
1. The exact DeepSeek API id of Flash V4.1. Until it is known, `deepseek-flash` stays.
2. `allow_shell` off now means "ask for each command" instead of "no shell".
3. Codex can read outside the workspace without asking, because its sandbox allows it. Asking
   there as well would need a stricter Codex sandbox and is not part of this design.
