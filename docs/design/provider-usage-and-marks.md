# Account usage repair, provider marks, and model display

Status: buildable. Profile: `EXECUTOR.md`. Extends `nexus-live-workspace.md`,
sections "Telemetry seams" and "panels"; where the two differ, this one wins.

The user asked for provider logos on workers. That overrides the "no logos"
line in `nexus.md` (near line 1328) **for provider marks only**. No other
third-party art is allowed by it.

The user also wants to see each agent's current model and reasoning level. That is
the section "Model and reasoning level" in 3, item 8 in 4, and 5.3.

## 1. What is wrong

Checked by reading the code, by one non-billable `account/rateLimits/read`
against the installed Codex 0.180.0-alpha.5.1, by one against the same Codex
signed out, and by the protocol types that Codex generates.

The ordinary Codex reply has the shape today's parser expects. The main path
works; the faults are around it.

| # | Finding | Where | Verdict |
|---|---|---|---|
| D1 | Claude usage is lost on every restart; the panel is empty until a Claude turn reports | `session.cpp:312-322`: `account` starts empty, nothing is saved | Confirmed |
| D2 | Saving any setting, even "Agents at once", wipes Claude usage. During a run it stays empty until the next run, because the running runner is then a retired generation | `session.cpp:318`, `:381` | Confirmed, new |
| D3 | An old "Unavailable" stays under real windows that arrive later | `session.cpp:348`: a partial update has an empty note, so the note is not touched | Confirmed (lead 2) |
| D4 | The Claude note drawn twice | `Session` never calls `refresh_account("claude")` (`session.cpp:307`), so that account note is never made | Rejected in practice (lead 2) |
| D5 | DeepSeek draws "Balance insufficient for API calls" twice, and "Unavailable" twice | `panels.cpp:942-956`: once by the panel, once as the account note | Confirmed, new |
| D6 | `limitId: null` gives no windows, and that empty result clears known data. Codex types declare `limitId: string \| null` | `provider_usage.cpp:148`, `cli_runner.cpp:1428-1437` | Confirmed (lead 3) |
| D7 | Buckets that cannot be read also count as an authoritative empty reply | `cli_runner.cpp:1429-1437` checks only the outer shape | Confirmed (lead 3) |
| D8 | Use above 100% is discarded | `provider_usage.cpp:51-56` | Confirmed (lead 4) |
| D9 | The slot is chosen by the text `Weekly limit` | `cli_runner.cpp:955` | Confirmed; harmless today, fragile (lead 5) |
| D10 | Every failure says only "Unavailable". A signed-out Codex answers `-32600 codex account authentication required to read rate limits`; the user is not told | `cli_runner.cpp:1511-1558` | Confirmed (lead 6) |
| D11 | Rows and refreshes use the ids `claude`, `codex`, `deepseek`. A second Codex provider gets neither; a `claude` with a key or address shows meters that can never fill | `session.cpp:307`, `panels.cpp:934-942` | Confirmed (lead 7) |
| D12 | An idle app shows Codex as "Stale" after 5 minutes, and "Awaiting reset update" for ever after a reset, although reading it is free | nothing refreshes by time: `session.cpp:304-310` | Confirmed, new |
| D13 | An event with a reset time but no percentage erases the known percentage of the same period | `session.cpp:350-353`, `cli_runner.cpp:1503-1504` | Confirmed, new |
| D14 | A failure that follows an unpolled success drops that success | `session.cpp:335-342` ignores the windows of a failed update | Confirmed, rare |
| D15 | The badge shows the model from the settings, not the one in use. The Claude CLI reports the real model in `system/init` and in each assistant message; Codex reports model and reasoning in its thread reply. Nothing reads either, and changed settings also change the badges of old runs | `agent_windows.cpp:58`, `windows.cpp:70`, `cli_runner.cpp:685-712`, `:1339-1361` | Confirmed, new |

Sound, leave as they are: one read per provider per 10 s with one trailing read
(`probe_loop`), merging two runners by observation time, no secrets in
snapshots, the DeepSeek balance request itself.

## 2. Behaviour that changes

- The last observed Claude and Codex windows survive a restart, as stale.
- Saving settings keeps usage of providers whose account settings did not change.
- Codex usage is read again when it is stale, at most every 5 minutes.
- Percentages from 0 to 1000 are accepted (before: 0 to 100).
  `utilization: 2.5` now gives `250.0`. **An existing test in
  `tests/test_provider_live.cpp` ("Claude windows…", `bad_util`) expects no
  percentage and must change.**
- `rateLimits` with a missing or null `limitId` counts as `codex`. A different
  id is still refused.
- `AccountTelemetry::note` no longer carries "Unavailable" or the Claude hint.
  Reasons of failed reads go to the new field `problem`.
- Without any window, one message is shown instead of two "unavailable" lines.
- Providers without a usage source show one line and no empty meters.
- `"result": null` no longer clears Codex usage; it is an unknown format.
- Badges of agents and output rows show the model of that turn, not the setting.

## 3. Contracts between core and app

### `src/core/nexus/provider_usage.h` (changed)

```cpp
// Facts about one slot. Each is a wall-clock time, 0: never. A runner only raises them and
// repeats them in every later snapshot, so they survive a snapshot nobody polled.
struct AccountSlotTimes {
  // Observation time of the newest window for which merge_partial returned false: its period
  // could not be matched. It asks for a read of this slot.
  std::int64_t reset_lost_ms = 0;
  // End of the newest successful read that was complete or itself brought this slot.
  std::int64_t answered_ms = 0;
  // End of the newest complete successful read that lacked this slot.
  std::int64_t cleared_ms = 0;
};

struct AccountTelemetry {
  // ... existing fields unchanged ...
  std::string note;      // now only "Balance insufficient for API calls" or empty
  std::string problem;   // why usage is missing or old; one of the texts below, or empty
  std::int64_t read_ms = 0;   // when an account read ended, well or not; 0: not from a read
  AccountSlotTimes short_times, weekly_times;
  std::int64_t balance_cleared_ms = 0;   // like cleared_ms, for the balance
};

inline constexpr std::int64_t usage_fresh_ms = 300'000;
// Marked stale, older than usage_fresh_ms, or at/past its reset.
// Exactly usage_fresh_ms old is still fresh.
bool usage_stale(const UsageWindow&, std::int64_t now_ms);

// The id decides label and slot. Known: "five_hour", "seven_day", and "<n>m" with n
// from 1 to 10080 and no leading zero. Label of an unknown id: empty.
std::string usage_window_label(std::string_view id);
bool is_weekly_window(std::string_view id);        // "seven_day", "10080m"

// False if incoming is older than prior, or if incoming has no percentage while prior
// has one for the same id and the same reset (both known, at most 60'000 ms apart).
// True without a prior.
bool supersedes(const UsageWindow& incoming, const std::optional<UsageWindow>& prior);

// For partial updates. Changes nothing if incoming does not supersede known. Returns
// false if known had a reset, incoming has none, and it cannot be the same period.
bool merge_partial(std::optional<UsageWindow>& known, UsageWindow incoming);
```

`merge_partial`, when `incoming` supersedes, has the same id and has no reset, while
`known` has one:

- **Same period:** the known reset is later than `incoming.observed_ms`, and both
  percentages are known with the incoming one not lower. Take the new percentage and
  observation time, keep the known reset, return true.
- **Otherwise** the period cannot be matched. Take `incoming` with an unknown reset
  and return false. The caller raises `reset_lost_ms` of that slot to
  `incoming.observed_ms`.

In every other case that supersedes, `incoming` replaces `known` and the result is
true. Complete replies do not use this function: a null reset there is a fact.

Labels stay as they are: `5-hour limit` (`five_hour`), `Weekly limit` (`seven_day`,
`10080m`), `5h limit` (`300m`), `15m limit`, `2d limit`.

### `src/core/nexus/cli_runner.h` (changed)

```cpp
enum class AccountMeter { none, claude_limits, codex_limits, antigravity_limits, deepseek_balance };
AccountMeter account_meter(const ProviderConfig&);
bool reads_usage(AccountMeter);   // can be asked for at any time, without a turn

struct AccountReply {
  std::vector<UsageWindow> windows;
  bool complete = false;    // it speaks for the whole account: a missing window is really absent
  std::string problem;
};
// The reply to account/rateLimits/read, result or error. Never throws.
AccountReply parse_codex_account(std::string_view line, std::int64_t now_ms);
// The output of `agy usage --json`. Never throws.
AccountReply parse_antigravity_account(std::string_view output, std::int64_t now_ms);
```

`account_meter`, first match wins:

| Provider | Result |
|---|---|
| `enabled == false` | `none` |
| kind codex, `base_url` and `api_key_env` empty, any id | `codex_limits` |
| kind antigravity, `base_url` and `api_key_env` empty, any id | `antigravity_limits` |
| kind claude, id `claude`, `base_url` and `api_key_env` empty | `claude_limits` |
| id `deepseek`, `official_deepseek_origin(base_url)` | `deepseek_balance` |
| anything else | `none` |

Only the id `claude` can use the Claude login (`uses_claude_login`), so that
row keeps its id test.

`parse_claude_windows` and `parse_codex_windows` keep their signatures. The
second is still used for notifications.

### `src/core/nexus/usage_store.h` (new; `src/core/usage_store.cpp`)

```cpp
// Last observed subscription windows, in <data_dir>/account-usage.json.
std::vector<AccountTelemetry> load_account_usage(const HostEnv&, const Config&,
                                                 std::int64_t now_ms);
bool save_account_usage(const HostEnv&, const Config&,
                        const std::vector<AccountTelemetry>&);
```

```json
{"schema":1,"accounts":[{"provider":"claude","windows":[
  {"id":"five_hour","used_percent":25.0,"resets_ms":1800003600000,"observed_ms":1800000000000},
  {"id":"seven_day","used_percent":60.0,"observed_ms":1800000000000}]}]}
```

- Unknown values are left out, not written as null. Nothing else is written: no
  label, note, problem, balance, account id, path, key or raw reply.
- Saved and loaded only for `claude_limits`, `codex_limits` and `antigravity_limits`. Claude
  accepts only `five_hour` and `seven_day`; Codex and Gemini only `<n>m`. Others are skipped.
- Loading takes the label from the id and sets every window `stale`.
- A window is skipped if `observed_ms` is missing, not positive, after `now_ms`
  or more than 604'800'000 ms before it. A bad percentage (not finite, below 0,
  above 1000) or reset (not positive, past year 9999) drops that field; a window
  with neither is skipped. The first window per slot wins.
- A missing file, a file over 64 KiB, bad JSON or another schema gives an empty
  list. It is not an error and is not shown.
- Saving writes a temporary file in the same folder, then replaces the target.
  With an empty `local_app_data` or any failure it returns false and leaves an
  existing file whole. With several app instances the last writer wins.

### Texts in `problem`

Provider text is never copied into it.

| Case | `problem` | Effect on known data |
|---|---|---|
| Codex result with windows, all readable | empty | replaces all |
| One bucket readable, another present but not | empty | partial: replaces only what it has |
| Codex reports no windows | `No usage limits reported for this account` | clears |
| Error whose message contains `authentication required`, any case | `Sign in to Codex with ChatGPT to see usage` | clears |
| Error `-32601`, or message contains `unknown variant` | `This Codex version does not report usage` | clears |
| Any other error | `Codex could not read usage` | stale |
| Result not recognised, also `null` | `Codex sent usage in an unknown format` | stale |
| Codex provider not available | `Codex is not available` | stale |
| Process did not start | `Could not start Codex` | stale |
| Deadline passed, or the process ended by timeout | `Codex did not answer in time` | stale |
| Process ended before answering | `Codex closed before reporting usage` | stale |
| Gemini: the output has the weekly or 5-hour window | empty | replaces all |
| Gemini: nobody is signed in to the CLI | `Sign in to Gemini to see usage: run agy in a terminal` | clears |
| Gemini failures | as for Codex, with `Antigravity` for `Codex` | stale |
| DeepSeek key missing | `No API key for the balance` | clears |
| DeepSeek 401 or 403 | `DeepSeek rejected the API key` | stale |
| DeepSeek status 0 | `DeepSeek could not be reached` | stale |
| Other DeepSeek status | `DeepSeek answered with HTTP <status>` | stale |
| DeepSeek 200, unreadable | `DeepSeek sent the balance in an unknown format` | stale |

"Clears" is `full_snapshot = true, probe_failed = false`. "Stale" is
`full_snapshot = false, probe_failed = true`.

`parse_codex_account` picks the bucket like this: `rateLimitsByLimitId.codex` if
it is an object, else `rateLimits` if it is an object whose `limitId` is missing,
null or `codex`. "Reports no windows" means only this: a bucket was picked, and both
`primary` and `secondary` are present in it and null. Everything else without windows
is "not recognised", also a null or empty `result`, an empty map, or a bucket without
the two keys. The Codex types require a result object with `rateLimits`, and no
supported version is known that answers null for "no limits".

With at least one window, a missing or null slot counts as absent and the reply is
complete. A second short window that loses to a shorter one was readable, so the
reply stays complete.

### Model and reasoning level

`events.h`:

```cpp
struct ModelInfo {
  std::string model, effort;        // empty: the program's own default, not reported
  bool model_reported = false;      // the provider named it; else it is from the settings
  bool effort_reported = false;
};
// EventKind gets `model` as its last value; wire name "model".
// Event gets       std::optional<ModelInfo> model;
// AgentState gets  std::map<std::uint64_t, ModelInfo> turn_models;

// Of the latest turn. nullopt if that turn has none, or if the agent has moved to
// another provider since: turn_providers[latest_turn] != provider.
std::optional<ModelInfo> current_model(const AgentState&);
```

`turn.h`: `TurnEventKind` gets `model` as its last value, `TurnEvent` gets
`ModelInfo model;`.

One line in `events.jsonl`; empty or false fields are written too:

```json
{"seq":7,"time_ms":1,"kind":"model","agent":"t1","provider":"claude","turn":3,
 "model":{"model":"claude-haiku-5-5","model_reported":true,"effort":"high","effort_reported":false}}
```

(Other common keys as `to_line` writes them.) A `model` value of the wrong type makes
the line invalid, like every other field. An event without `model` changes nothing.

**Sources per turn.** The runner uses the settings it was made with, so settings saved
during a run do not change what the run shows.

| Turn | Model | Reasoning |
|---|---|---|
| Any, first event of the turn | `ProviderConfig::model`, not reported | `ProviderConfig::effort`, not reported |
| Claude kind, also DeepSeek | `model` of `system/init`; then `message.model` of stream `message_start` and of `assistant` events. Reported. Skip empty and `<synthetic>`, and events with a `parent_tool_use_id` | never reported by the stream: stays the setting |
| Codex App Server, once the turn is confirmed | `result.model` of `thread/start` or `thread/resume`, if no model is set or it equals the set one. Reported | `result.reasoningEffort`, only if no effort is set. Reported |
| Codex App Server, during the turn | `model/rerouted` with this `threadId` and `turnId`: `toModel`. `thread/settings/updated` with this `threadId`: `threadSettings.model`, unless this turn was rerouted. Reported | `thread/settings/updated`: `threadSettings.effort`. Reported |
| Codex exec | nothing more | nothing more |
| Gemini | the current `model` option of the ACP session, at its start and when it changes. Reported | the current `thought_level` option, likewise. Reported |

**Precedence**, for each of the two fields on its own: a reported value beats a
setting; among reported values the latest event wins; an empty value never replaces
anything. The fold in `apply` does this for each turn, so it holds on replay too.

**A reroute beats thread values.** `model/rerouted` names the turn; the thread reply and
`thread/settings/updated` describe only the thread and do not say that a reroute was
undone. So after a matching reroute the runner sends no thread-level model for that turn,
whatever arrives later; only another matching reroute changes it. The runner does this,
because the saved event does not tell the sources apart. The reasoning level of
`thread/settings/updated` is still used. The next turn starts without this rule.

- **Retry or next turn:** a new turn id starts empty, then gets its own settings and
  reports. Nothing is carried over from the turn before.
- **Provider change:** from the move until the new provider's first `model` event,
  the values are unknown. The old provider's model is never shown beside the new one.
- **History:** only from the saved events, never from the present settings. Runs saved
  before this change show `Unknown`.
- An older app skips the new line, because it does not know the kind.

## 4. Core — `agent-implementer`

Owns `src/core/**`. Tests go to `tests/test_provider_live.cpp`,
`tests/test_live_workspace.cpp` and the new `tests/test_usage_store.cpp`.
`CMakeLists.txt` finds new core files and tests itself.

1. **Parsers** (`provider_usage.cpp`). Accept fractions 0 to 10 and percentages 0
   to 1000. Labels come from `usage_window_label`. Apply the bucket choice of
   section 3 to `parse_codex_windows` too. Keep the rule that a bucket without a
   known duration is not assigned.
2. **Slots.** `attach_windows` uses `is_weekly_window(window.id)`.
3. **Probe.** Switch on `account_meter`. Set `problem` from the table, never `note`.
   `read_codex_account` returns the parsed reply or the failure text.
   Every result of a probe, good or bad, gets `read_ms` = the wall clock when it
   ended. Passive updates (Claude events, Codex notifications) leave it 0.
   `publish_account` uses `merge_partial` for partial updates; a failure keeps the
   previous windows, balance and note, marks them stale and sets `problem`.
   When `merge_partial` returns false it raises `reset_lost_ms` of that slot.
   A successful read also sets, from its own reply and **before** any window of the
   previous snapshot is copied in:
   - complete: `answered_ms` of both slots, and `cleared_ms` of each slot and
     `balance_cleared_ms` if the reply lacks it, all to its `read_ms`;
   - partial: `answered_ms` of only the slots in the reply, to its `read_ms`.

   A failed read and a passive update set neither. Every later snapshot, of any kind,
   keeps the largest value of each of these times, so an update that was replaced before
   `Session` polled still delivers its loss, answer and clearing. A window or balance
   observed at or before its clear time is not put into a snapshot; a passive update that
   has nothing left after this changes nothing.
4. **Session merge** (`merge_account`). The outcome of reads has its own time, apart
   from the window times. A failed or full item without `read_ms` counts as read at
   `options.now_ms`. A passive update is an item with `read_ms` 0 that is neither failed
   nor full. Keep for each provider these times, each of which only grows:

   | Time | Is the largest |
   |---|---|
   | `last_read` | `read_ms` of all reads, with the outcome of that read |
   | `last_failed` | `read_ms` of the failed reads |
   | `last_passive` | `observed_ms` of a window with a known percentage in a passive update |
   | `reset_lost`, per slot | `reset_lost_ms` of all items, and `observed_ms` of each window for which `merge_partial` returned false in `Session` |
   | `answered`, per slot | `answered_ms` of all items, and `read_ms` of the full successful items |
   | `cleared`, per slot and for the balance | the clear times of all items, and `read_ms` of the full successful items that lack it |

   What a partial read brought is known only from `answered_ms`. A window in the item
   proves nothing: it can be a copy from before the read.

   - **Clear times first.** Raise `cleared` from all items of the update, also when a later
     read already owns the outcome. A window or balance observed at or before its clear
     time is removed, and is never taken from any item, also not from a failed one. One
     observed later stays. If `merge_partial` kept a reset in `Session`, that reset belongs
     to the older window that brought it: once `cleared` reaches the observation time of
     that window, drop the reset and keep the rest. This is not a loss.
   - **Then the windows.** Partial and failed items use `merge_partial`, full ones
     `supersedes`. This also holds for the windows of a failed item (D14). Take the
     items of both runners in one update together, and merge each slot oldest
     observation first; at equal times the passive one first.
   - **Then the outcome.** An item whose read is later than `last_read` replaces the
     stored outcome: its `problem`, and whether it failed. Any other item leaves it, so a
     copy that a runner publishes again changes nothing. Clearing does not depend on
     this step.
   - **Balance and `note` are one value.** The balance with the newest `balance_observed_ms`
     is shown, from any item, also a failed one, with the `note` of that same item. When
     the balance is cleared, `note` becomes empty. An item without a balance never changes
     `note` in any other way. So if a failure arrives before the older complete read that
     lacks the balance, that read still removes balance and `note`, and the `problem` stays
     that of the failure.
   - **What is shown** is worked out again after every item, whatever its kind: if
     `last_passive > last_read`, `problem` is empty and `probe_failed` false; else both
     are those of the stored outcome. So a failure that arrives after a later
     notification sets `last_read`, but shows nothing.
   - **Freshness.** `Session` works out the state itself. A window or balance is stale if
     it was observed at or before `last_failed`, or by its age or reset, or if it is
     still the one loaded from the file. `last_failed` counts also while `probe_failed`
     is shown as false: a notification renews only the windows it brings. The `stale`
     that a failed item puts on its copies is not taken over. So a replayed failed
     snapshot does not age a window observed after that read, and its old copies stay
     stale.

   What is shown must not depend on which runner is polled first. A loss found by
   `Session` can: at worst it costs one more free read.
5. **Refresh.** `refresh_account` serves `codex_limits`, `antigravity_limits`
   and `deepseek_balance`.
   `poll_account` also requests a read for a `codex_limits` or `antigravity_limits` provider if
   `probe_failed` is shown, one of its windows is `usage_stale`, or
   `reset_lost > answered` for either slot, and at least 300'000 ms have passed since the
   last request of any kind for that provider, by `options.now_ms`. So a loss is answered
   only by a successful read that ended at or after it and was complete or itself brought
   that slot, with or without a reset. A failed read answers nothing; the `answered_ms` in
   a failed item is that of an earlier success. A provider without windows and
   without a failure is not polled. Claude and DeepSeek are never refreshed by time.
6. **Settings.** Account settings are `enabled`, `kind`, `base_url` and
   `api_key_env`. On save, a provider with the same id and the same account
   settings keeps its telemetry and times; every other one is cleared. Keep for
   each provider the generation in which its account settings last changed, and accept data
   from the execution runner if its generation is not older than that. All
   providers with a refreshable meter are read again after a save, as now.
7. **Saving.** Load once at session start, before the first refresh, and seed the
   observation times. Save when a saved value changed: at most every 5000 ms by
   `options.now_ms`, and when the session is destroyed or its settings are saved.
   Demo mode neither loads nor saves.
8. **Model and reasoning.** Follow the tables in section 3.
   - The runner sends `TurnEventKind::model` with the settings as the first event of a
     turn, then one more each time a reported value differs from the last one sent.
   - Codex App Server values are sent when the turn is confirmed, beside the session
     event, so a fallback to exec leaves no value behind. `thread/settings/updated` has
     no `turnId`: handle it before the `turnId` test, and only for this thread.
   - The engine passes the event on with agent, provider and turn. It must **not** set
     `saw_progress`: that would turn a rejected start into a lost turn.
   - `apply` ignores a `model` event for a turn that is not in `turn_providers`.
   - **Redact first, shorten last.** The runner redacts the whole original value of both
     fields and does not shorten it. `Session` redacts the whole value again in
     `hide_keys`, because it can know keys that the runner does not, and only then takes
     the first line, at most 128 bytes (`cut_text`). It shortens also when there are no
     keys, where `hide_keys` returns early. Nothing before that point may cut the value:
     half a key no longer matches and would be saved.
   - The demo script reports `demo-<provider>` and `medium` for each turn.

Not allowed: reading CLI login files, other endpoints, or a billable turn.

## 5. App — `frontend-implementer`

Owns `src/app/**` and `CMakeLists.txt`. Pure tests go to
`tests/test_agent_windows.cpp`.

### 5.1 Usage panel

`src/app/agent_windows.h` gets the text; `panels.cpp` only draws it.

```cpp
struct UsageMeterView {
  std::string title, value, reset, freshness;   // empty: draw nothing
  std::optional<float> fraction;                // bar, 0 to 1; none: no bar
  bool over_limit = false;                      // 100% or more
  bool stale = false;
};
struct AccountView {
  std::string heading;
  std::vector<UsageMeterView> meters;           // short window, then weekly
  std::vector<std::string> balances;
  std::string freshness;                        // of the balance
  std::vector<std::string> messages;
};
AccountView account_view(const ProviderConfig&, bool available,
                         const AccountTelemetry* account, std::int64_t now_ms);
```

`providers_panel` finds the `ProviderConfig` by id in `session_.config()`; no
provider id is compared there any more. Move `local_time` here from `panels.cpp`.

| State | `heading` | Content |
|---|---|---|
| Disabled | empty | nothing; the row already says `Disabled in settings` |
| `none`, enabled | empty | message `Account usage is not available for this provider` |
| Claude, never observed | `Account usage` | message `Updates when Claude reports usage`; if not `available`: `Unavailable` |
| Codex, never observed, no problem | `Account usage` | message `Reading usage...` |
| Codex, no window, problem | `Account usage` | message = `problem` |
| Fresh | `Account usage` | title = label; `25.0% used`; reset text; `Updated YYYY-MM-DD HH:MM` |
| Stale or restored | same | same values; `Stale · YYYY-MM-DD HH:MM` |
| Past reset | same | last percentage kept; `Awaiting reset update`; `Stale · …` |
| Over limit | same | `112.0% used`, `fraction` 1, `over_limit` true |
| No percentage | same | `Usage unavailable`, no bar |
| Read failed, windows known | same | stale meters, then message = `problem` |
| One window missing | same | its meter has only the title `Short-window usage unavailable` or `Weekly usage unavailable` |
| DeepSeek | `Remaining balance` | `<currency> <total>` rows, freshness, then `note`, then `problem`, each once; without rows the first message is `Unavailable` |

Reset texts stay those of `usage_reset_text`. Draw the bar in `error` when
`over_limit`, at 0.5 opacity when `stale`. Messages are `ivory_shade`; `note` and
`problem` may be `gold_light`.

### 5.2 Provider marks

One function, in `src/app/theme.{h,cpp}`:

```cpp
struct ProviderIdentity;   // app/agent_windows.h
// `size` is the side of the square in real pixels: pass px(14), not 14.
void draw_provider_mark(ImDrawList*, ImVec2 centre, float size,
                        const ProviderIdentity&, float alpha = 1);
```

In `agent_windows.h`, so that it can be tested without a window:

```cpp
// UTF-8 of the glyph in the marks font; empty for `other` and `unassigned`.
std::string_view provider_mark_glyph(ProviderMark);
```

**Method: a tiny embedded font.** Four glyphs in one TrueType font, held as a
byte array in `src/app/provider_marks_font.h`:

- `inline constexpr unsigned char provider_marks_ttf[]`, codepoints U+E001
  `claude`, U+E002 `codex`, U+E003 `deepseek`, U+E004 `gemini`.
- ImGui rasterises it at the exact pixel size, so marks stay sharp at every DPI
  and the holes of the OpenAI mark come from its outline. The font atlas owns the
  texture, so there is no texture lifetime to manage.
- 2400 units per em, ascent 2400, descent 0, advance 2400, the 24×24 view box
  mapped to the full em. Text of size S then fills exactly an S×S square whose
  upper left corner is the text position: `centre - S/2`, both rounded.
- Load it in `load_fonts()` with `AddFontFromMemoryTTF` as its own `ImFont`
  (`Fonts::marks`), with `FontDataOwnedByAtlas = false`. Do not merge it into the
  text font: Font Awesome uses the same private range.
- Add the header to the `nexus` target. Packaging does not change.

A trial build with the first three glyphs was 2264 bytes with 1, 8 and 4 contours.

**Shapes.** Take them from Simple Icons (CC0 1.0), which records the vendor's
own source. Pin the version and check the SHA-256 of the SVG file:

| Mark | File | Vendor source on record | SHA-256 |
|---|---|---|---|
| Claude | `simple-icons@16.41.0/icons/claude.svg` | https://claude.ai | `2d6fda79eb18ddccca35b799eeb3cece0dfabc22520ce3b10abd25668df9fa93` |
| OpenAI | `simple-icons@15.22.0/icons/openai.svg` | https://openai.com/brand | `2b4a04ddc2395b20d168694d3850ce2050a702c4a0cdeb4d8b31b9a970481a8c` |
| DeepSeek | `simple-icons@16.41.0/icons/deepseek.svg` | https://www.deepseek.com | `7a55a0a7391d116eba7d32807d6838478f9209f6034612941e74fbb14934e2ef` |
| Gemini | `simple-icons@16.41.0/icons/googlegemini.svg` | https://gemini.google.com | `a6228d8846040401e941a39ed17459785e8324dbb7b870ce84233c9b3e9863a0` |

Base address: `https://cdn.jsdelivr.net/npm/`. OpenAI needs the older version:
16.x no longer has it, and the pinned 16.41.0 address returns an error page.

- Commit the generator as `src/app/make_provider_marks.py`. It takes the folder
  of the SVG files, checks the hashes and writes the header. It uses `fonttools`
  (`parse_path`, `Cu2QuPen`, `FontBuilder`), installed in a temporary virtual
  environment. It is not part of the build. Set fixed font dates, so that the
  output is the same each time.
- The header names, for each mark, the package version, file, vendor source,
  hash and licence, and says that the marks belong to their owners and only
  identify the provider in use.
- If a file cannot be fetched or its hash differs, **report it. Do not draw or
  invent a shape.** The generator fails by default; with `--skip-missing` it leaves out
  that one glyph and its codepoint, and says so in the header. `.notdef` is empty.
- **Presence is tested for each glyph.** After loading the font, `load_fonts()` asks
  `Fonts::marks->IsGlyphInFont(codepoint)` for each of the three marks and keeps the
  answers. `draw_provider_mark` uses the glyph only if its own answer is true, else the
  gem. A loaded font alone proves nothing: ImGui draws an empty glyph for a missing one.

**Fallback.** `other`, no marks font, or a glyph that is not in it: `draw_gem` with radius `size * 0.43`.
`unassigned`: the present ring, radius `size * 0.36`. Marks use the colour of
`ProviderIdentity`; `alpha` applies to all of them. Remove the hand-drawn shapes
and the old function from `windows.cpp`.

| Place | Size | Rule |
|---|---|---|
| Floor label, `floor_view.cpp` `draw_labels` | `px(13)` | Between status icon and title, centred on the title line, `px(4)` after the icon; the title starts `px(5)` after the mark. Include it in the label width. If a crowded label is narrower than status, mark and padding, leave the mark out. No mark while the provider is empty |
| Task list, `panels.cpp` near 894 | `px(13)` | Replaces the gem, left of the provider name |
| `provider_tag`: agent details, provider rows, lead selectors, provider settings | `px(14)` | Slot `px(15)` wide, gap `px(5)`; tooltip = `accessible_name` |
| Closed lead selectors | `px(14)` | Drawn in the preview before the text, with `BeginComboPreview` |
| Report version rows; agent filter rows in Activity | `px(14)` | `provider_tag` before the row; move it to a function both files can use |
| Activity and Subagents badge | `px(14)` | Same place as now |

Skipped or cancelled agents: `alpha` 0.45 on the floor and in the task list. The
status icon stays where it is; no title starts under a mark. The name stays in text
wherever it is shown now. On the floor, the delayed tooltip appears for every hovered
label with a provider, and its last line is `accessible_name`, for example
`Provider: Claude`.

### 5.3 Model and reasoning level

In `agent_windows.h`:

```cpp
struct ModelText { std::string model, effort; };
ModelText model_text(const std::optional<ModelInfo>&);
// The model of one turn, for output rows; nullopt if that turn has none.
std::optional<ModelInfo> turn_model(const AgentState&, std::uint64_t turn);
```

Each of the two texts, on its own:

| Value | Text |
|---|---|
| Reported | the value, for example `claude-haiku-5-5` |
| From the settings, not reported | `sonnet (configured)` |
| Empty, but the turn has a `model` event | `Provider default` |
| No `model` event, no turn yet, or just moved | `Unknown` |

| Place | Shows |
|---|---|
| Agent details, after `Provider` | rows `Model` and `Reasoning` from `current_model` |
| Subagents row, under the badge | `<model> · <reasoning>` from `current_model` |
| Floor label tooltip, after the provider line | `Model: <model>` and `Reasoning: <reasoning>` |
| Badge tooltip and popup | the same two lines; in Activity from `turn_model` of that row's turn, for steering from the lead's turn that got it, else from `current_model` |

`provider_badge` gets the `std::optional<ModelInfo>` as a parameter and no longer draws
`ProviderIdentity::model`. That field stays: it is the setting, not what an agent uses.
The settings panel does not change.

## 6. Done checks

`NOW` is 1800000000000. "fresh/stale" is `MeterState`.

### Core

- **U1** `supersedes`: prior `five_hour`, 25%, reset NOW+3600000, observed NOW.
  Same reset, no percentage, observed NOW+1 → false. Reset 59'999 ms later → false.
  Reset 60'001 ms later → true. Same reset, 30%, observed NOW+1 → true. 30%,
  observed NOW-1 → false. No prior → true.
- **U2** `usage_stale`, fresh window observed at NOW, no reset: at NOW+300000 false,
  at NOW+300001 true. With reset NOW+10: at NOW+9 false, at NOW+10 true.
- **U3** Labels: `five_hour` → `5-hour limit`, `10080m` → `Weekly limit`, `300m` →
  `5h limit`, `15m` → `15m limit`; `0m`, `015m`, `10081m`, `abc`, empty → empty.
  `is_weekly_window`: true only for `seven_day` and `10080m`.
- **U4** Claude flat `five_hour`, `utilization` 1.12 → 112.0; 2.5 → 250.0; 10.5 and
  -0.1 → no percentage. Codex `usedPercent` 112 → 112.0; 1001 → none.
- **U5** `parse_codex_account`, `rateLimits` with `limitId: null`, primary 25% of 300
  min, secondary 60% of 10080 min → two windows, complete, no problem. The same
  without `limitId` → the same.
- **U6** `rateLimits.limitId: "other"` with a primary and no map → no windows, not
  complete, `Codex sent usage in an unknown format`.
- **U7** `"result":{"rateLimits":{"limitId":"codex","primary":null,"secondary":null}}` →
  no windows, complete, `No usage limits reported for this account`; the same bucket
  under `rateLimitsByLimitId.codex` too. `"result": null`, `{}`,
  `{"rateLimitsByLimitId":{}}`, `{"rateLimits":null,"rateLimitsByLimitId":null}` and
  `{"rateLimits":{"limitId":null}}` → no windows, not complete, unknown format.
- **U8** Primary 25% of 300 min, secondary 60% with `windowDurationMins: null` → one
  window `300m`, not complete, no problem. Primary alone, also with null duration →
  no windows, not complete, unknown format.
- **U9** Error `-32600 codex account authentication required to read rate limits` →
  complete, sign-in text. `-32600 Invalid request: unknown variant …` and `-32601` →
  complete, `This Codex version does not report usage`. `-32000 secret-token-123` →
  not complete, `Codex could not read usage`; the secret occurs nowhere.
- **U10** `account_meter`: the three defaults → `claude_limits`, `codex_limits`,
  `deepseek_balance`. Codex with id `codex-2` → `codex_limits`. `claude` with
  `base_url` or `api_key_env` → `none`. `deepseek` at `https://other.test` → `none`.
  Any disabled one → `none`.
- **U11** Runner with the fake Codex server, first a good reply, then `{}` or `null`: the
  windows stay with their percentages, stale, `probe_failed`, unknown format text.
- **U12** DeepSeek after a good balance: 401 → balance kept, stale, `DeepSeek
  rejected the API key`, insufficient note kept. First answer 503 → no balance,
  `DeepSeek answered with HTTP 503`.
- **U13** Session: failed Codex item with `problem`, then a partial window observed
  later → window shown, `problem` empty. An aged copy with the old observation time,
  after a newer failure → `problem` stays.
- **U13b** Two runners, Codex, no window known. The execution runner holds a
  notification observed at T1, the account runner a failure with `read_ms` T2 > T1.
  Both are polled in one update, account runner first → 25% shown, stale, `problem`
  and `probe_failed` stay. The same when the notification comes first. Observed at T2
  exactly → the same. Observed at T2+1 → fresh, `problem` empty. After that, the
  failure with `read_ms` T2 again → `problem` stays empty.
  In separate updates too, with a weekly window from T1 < T2 already known and a failed
  item that carries old copies from T1 of both windows: notification of the short window
  at T3 > T2, then the failure; and the failure, then the notification → both times short
  window of T3 fresh, weekly stale, `problem` empty, `probe_failed` false. The failed item
  once more → no change. A new failure with `read_ms` T4 > T3 → both stale, its `problem`.
  After that, a complete reply without windows and with `read_ms` T3 → both windows gone,
  `problem` and `probe_failed` still those of T4. The failed item with the old copies again
  → no change.
- **U13c** Window observed at T3, then a full reply without windows and with `read_ms`
  T2 < T3 → window stays. With `read_ms` T3 exactly → gone. With `read_ms` T4 > T3 → gone;
  a notification observed at T3 or at T4 afterwards → still gone; at T4+1 → shown.
- **U13d** `merge_partial`, known `300m`, 25%, reset NOW+3600000, observed NOW. 40%
  without reset at NOW+1000 → 40%, reset kept, true. 10% without reset → 10%, no reset,
  false. 40% without reset at NOW+3600000 → 40%, no reset, false. 40% with reset
  NOW+7200000 → that reset, true. An older observation → unchanged, true.
- **U13e** Session, Codex: after the 10% case, with 300'000 ms since the last request →
  one new `refresh_account("codex")`; with less → none until then. A complete reply
  with a null reset → no reset shown, no extra request. A failed read after the 10% case
  does not end the request. A complete one, or a partial one with `answered_ms` for the
  short slot, does; a partial one that brought only the weekly window does not (U13i).
- **U13f** Runner with the fake Codex server: one turn sends 25% with a reset, then 10%
  without, and nobody polls between them → the one snapshot has 10%, no reset, and
  `short_times.reset_lost_ms` equal to its `observed_ms`; the weekly one is 0, and so are
  both `answered_ms`. A third notification, 12% without a reset, before the poll →
  `short_times.reset_lost_ms` is still that of the 10%. Session that knows no
  window gets this snapshot → one new `refresh_account("codex")` once 300'000 ms have
  passed since the last request.
- **U13g** Session, Codex, clearing in either order. W: weekly 60%, no reset, observed NOW.
  E: complete reply without windows, `read_ms` NOW+10000, `No usage limits reported for
  this account`. F: failed item, `read_ms` NOW+20000, `Codex did not answer in time`. The
  clock is at NOW+20000.
  1. W, then E, F; and W, then F, E → both times no window, the `problem` of F,
     `probe_failed` true. The same if F carries a copy of W. E and F once more → no change.
  2. After 1, a weekly notification of 61% observed at NOW+10000 → still none. At
     NOW+10001 → 61%, stale, the `problem` of F stays.
  3. E brings short 30% observed NOW+10000 and only lacks the weekly window: E, F and F, E
     → short 30% stale, weekly gone, the `problem` of F.
  4. W, then only F, with no window and `weekly_times.cleared_ms` NOW+10000 → weekly gone,
     the `problem` of F.
  5. W with the reset NOW+3600000, and N: weekly 70% without a reset, observed NOW+15000,
     no F. W, N, E and W, E, N → both times 70%, fresh, no reset, `problem` empty. If the
     session started at NOW, there is no second request at NOW+300000.
- **U13h** Session, DeepSeek, clock at NOW+20000. B: complete reply `CNY 0.00` with the
  insufficient note, observed and `read_ms` NOW. E: complete reply without a balance, `read_ms` NOW+10000, `No API key for
  the balance`. F: failed item, `read_ms` NOW+20000, `DeepSeek could not be reached`.
  B, E, F and B, F, E → both times no balance row, `balance_state` unavailable, `note`
  empty, the `problem` of F. The same if F carries the balance and note of B. B, F without
  E → `CNY 0.00`, stale, note kept. After B, F, E a complete reply `CNY 5.00` without a
  note, observed and read at NOW+15000 → `CNY 5.00`, stale, `note` empty, the `problem` of F.
- **U13i** Session, Codex, a loss belongs to its slot. The session starts at NOW, which
  makes the first request. Known: short 25%, reset NOW+36000000, observed NOW. L: short 10%
  without a reset, observed NOW+1000. P: partial successful read, `read_ms` NOW+2000,
  weekly 60% observed NOW+2000, `weekly_times.answered_ms` NOW+2000,
  `short_times.answered_ms` 0. "Request" is a second `refresh_account("codex")`: none at
  NOW+299999, exactly one at NOW+300000.
  1. L, P and P, L → request. The same if P carries a copy of L.
  2. S instead of P: short 12% with the reset NOW+7200000, observed and `read_ms`
     NOW+2000, `short_times.answered_ms` NOW+2000. L, S and S, L → no request at
     NOW+300000. The same for L, S if S has 5% and no reset.
  3. L, then a complete reply without windows: `read_ms` NOW+999 → 10% stays, request.
     `read_ms` NOW+1000 → window gone, no request.
  4. L, then a failed item with `read_ms` NOW+3000, then short 11% without a reset observed
     NOW+4000 → `probe_failed` false, and still a request.
  5. The same as 1 for the weekly slot: weekly loses its reset, the partial read brings
     only the short window → request.
- **U13j** Runner with the fake Codex server, nobody polls until the end.
  1. A turn sends short 25% with a reset, then 10% without. Then a read answers with a
     primary whose `windowDurationMins` is null and a secondary of 60% for 10080 min → one
     snapshot: short 10% and weekly 60%, not full, `short_times.reset_lost_ms` =
     `observed_ms` of the 10%, `short_times.answered_ms` 0, `weekly_times.answered_ms` =
     `read_ms`. If another short notification of 11% follows before the poll → `read_ms` 0,
     and these three times are unchanged.
  2. A turn sends weekly 60%. Then a read gets the sign-in error of U9, and the next read
     gets `{}` → one snapshot: failed, unknown format text, no windows; `cleared_ms` and
     `answered_ms` of both slots are the same time, above 0 and before `read_ms`.
- **U14** Session: failed item that carries a window never seen before → window
  present and stale.
- **U15** Session, Claude 25%: save settings with only `max_parallel` changed → still
  25%. The runner of the active run then reports 30% later → 30%. Save with
  `api_key_env` set on `claude` → no windows, and later data from the old runner is
  ignored.
- **U16** Session, Codex window fresh, clock moved by 300'001 ms → exactly one new
  `refresh_account("codex")`, also after ten updates; another 300'000 ms later, still
  stale → one more. No timed call for `claude` or `deepseek`, and none for a Codex
  provider that has no window and no failure.
- **U17** Two enabled Codex providers `codex` and `codex-2` → both are refreshed at
  the start.

### Model and reasoning level

- **M1** `model` event of section 3: `to_line`, then `event_from_line` → equal. With
  `"model": "x"` as a string → nullopt. A saved run without `model` events →
  `current_model` is nullopt.
- **M2** Claude with the setting `sonnet` and `high`, stream names `claude-haiku-5-5` →
  first `sonnet`/`high`, both not reported; at the end `claude-haiku-5-5` reported and
  `high` not reported.
- **M3** Claude stream: `init` says A, a later assistant event says B → B. `<synthetic>`,
  an empty name, or an event with `parent_tool_use_id` → no change.
- **M4** Codex App Server, nothing set, reply `model: "gpt-x"`, `reasoningEffort: "medium"`
  → both reported. `reasoningEffort: null` → effort empty. Setting `low`, reply `medium`
  → `low`, not reported. Then `model/rerouted` to `gpt-y` → `gpt-y`; with another
  `turnId` → no change. After the matching reroute, `thread/settings/updated` for the same
  thread with `gpt-x` and `high` → still `gpt-y`, reasoning `high` reported. A second
  matching reroute to `gpt-z` → `gpt-z`. Settings first, then the reroute → the reroute.
  Without a reroute the settings model is shown. The next turn on that thread, reply
  `gpt-x` → `gpt-x`.
- **M5** App Server unsupported, exec used, setting `gpt-x` → `gpt-x`, not reported.
- **M6** Fold: reported A, then an event with the setting S → A. Two reports → the later.
  Event of turn 1 while turn 2 is the latest → `current_model` still that of turn 2.
- **M7** Turn 1 reported A, turn 2 started, no event yet → nullopt. Provider moved from
  `claude` to `codex` before a new turn → nullopt.
- **M8** Settings changed during a run, and another run opened from history → both keep
  the values of their events.
- **M9** A turn that sends only `model` and then ends `unavailable` is treated as a
  rejected start, as without the event.
- **M10** A model name that contains a configured key → `[redacted]` in state and file.
  Boundary: 120 bytes `m`, then a 32-byte key, so that the key crosses byte 128 → neither
  state nor file has any part of the key, not even its first 8 bytes. The same for the
  reasoning level. The same in `Session` with a scripted runner that sends the value
  unredacted, with a key that only `Session` knows. A name of 200 bytes without a key
  leaves the runner whole and is at most 128 bytes in state and file.

### Saved usage

- **S1** Save the example of section 3, load at NOW+1000 → 25.0 and 60.0, labels
  `5-hour limit` and `Weekly limit`, original observation times, both stale.
- **S2** Observed at NOW: loaded at NOW+604800000 → present; at NOW+604800001 → gone;
  at NOW-1 → gone.
- **S3** No file, `{`, schema 2, an array, a file of 65537 bytes → empty list each.
- **S4** Percentage `-1` or `"25"` → dropped, reset kept. Id `<b>key</b>` → skipped.
- **S5** Accounts with note, problem and balance `SENTINEL`, saved → the file has no
  `SENTINEL`, no DeepSeek entry, and only the keys of section 3.
- **S6** Provider now disabled, or `claude` with an `api_key_env` → not loaded.
- **S7** Session gets Claude `five_hour` 25%; destroy it; a new session with the same
  folder and a silent runner → 25%, stale, original time, before any update.
- **S8** Session: 100 changes with the clock standing still → the file is written at
  most once before the session ends; the last value is in it afterwards.
- **S9** Empty `local_app_data` → save returns false and creates nothing. Demo mode →
  no file.

### App, automatic

- **A1** Claude, `available`, no account → heading `Account usage`, no meters, messages
  exactly `Updates when Claude reports usage`.
- **A2** Codex, no account → `Reading usage...`; with the sign-in problem → only that text.
- **A3** 25%, observed NOW, reset NOW+3661000, at NOW → `25.0% used`, fraction 0.25,
  `Resets in 1h 01m 01s`, freshness starts with `Updated `. At NOW+300001 → freshness
  starts with `Stale · `, value unchanged.
- **A4** 112% → `112.0% used`, fraction 1, over limit. 100% → over limit. 99.9% → not.
- **A5** At its reset → percentage kept, `Awaiting reset update`, stale.
- **A6** No percentage → `Usage unavailable`, no fraction. Only the weekly window
  known → first meter has only `Short-window usage unavailable`.
- **A7** DeepSeek `CNY 0.00`, insufficient, 401 later → one balance row; messages
  exactly the note, then the problem. No account → messages exactly `Unavailable`.
- **A8** Disabled → everything empty. `claude` with an API key → no heading, no
  meters, the "not available for this provider" message.
- **A9** `provider_mark_glyph`: `\xEE\x80\x81`, `\xEE\x80\x82`, `\xEE\x80\x83`,
  `\xEE\x80\x84` for claude, codex, deepseek, gemini; empty for `other` and `unassigned`. `provider_marks_ttf`
  begins with `00 01 00 00`.

- **A10** `model_text`: A reported, `high` not reported → `A`, `high (configured)`.
  Empty `ModelInfo` → `Provider default` twice. nullopt → `Unknown` twice.
- **A11** `turn_model`: turn 1 with A, turn 2 with B → each its own; turn 9 → nullopt.

### Inspect

- **V1** `nexus --demo --screenshot …` at 1280×720 and 1920×1080: each worker label
  shows its provider's mark; status icon and title are free; crowded labels do not
  overlap more than before.
- **V2** The three marks side by side at 12, 14, 16, 28 and 42 px, next to the SVG
  files: recognisable, and the OpenAI mark has its holes at 12 px.
- **V3** Display scale 100%, 150% and 200%, also changed while running: sharp marks.
- **V4** A skipped and a cancelled worker: dimmed mark on the floor and in the list.
- **V5** Every place of the table in 5.2, with a custom provider too (gem). Hovering
  gives the provider's name.
- **V6** Real app, idle: Codex values agree with Codex's own status. After a Claude
  turn and a restart, Claude shows the old value as `Stale` with its time.
- **V7** `account-usage.json` of the real app holds only the keys of section 3.
- **V8** A temporary build whose font lacks the Claude glyph (`--skip-missing`): Claude
  shows the gem everywhere, OpenAI and DeepSeek show their marks. Not committed.
- **V9** Model and reasoning in every place of 5.3, live and in an old run. In a real
  Claude run with an alias set, the full model name replaces the alias.

## 7. Order

Tests, core and app can start at once from section 3. The app cannot link
`account_meter`, `problem` and `ModelInfo` until the core has them, so the marks (5.2)
come first there. Then: full build, all tests, inspection.

## 8. Assumptions and limits

- **Not verified:** that Claude's `unifiedWindows.*.utilization` is a fraction for
  non-zero use. The recorded fixtures only have 0; the published SDK type of the flat
  field says fraction. A percentage above 10 sent there by mistake would be refused,
  not shown as thousands. The first real Claude turn in V6 settles it.
- **Not verified:** the exact message for a Codex signed in with an API key. The match
  on `authentication required` should cover it; otherwise it reads `Codex could not
  read usage`.
- **Not verified:** how the marks look at 12 to 16 px. The trial font was built, but
  not viewed. V2 decides.
- Signing in to a different Claude account outside the app cannot be noticed without
  reading login files. The old account's windows show as stale until the next Claude
  turn, for at most 7 days. Codex corrects itself with its first read.
- Claude does not report its reasoning level in the recorded streams, so it is shown as
  `(configured)` or `Provider default`, never as fact. The same holds for Codex exec.
- **Not verified:** when a real Codex sends `thread/settings/updated` and
  `model/rerouted`. Both are in its generated types; the display works without them.
- Claude has no free way to be asked in this design, so its values age between turns.

## 9. Out of scope

Claude usage by request, saving balances, usage history, per-model limits, credits,
notifications, other brand art, choosing a model per agent, and changes to `nexus.md`.

No open question blocks the build. For the user to know: the marks are trademarks of
their owners. They are used here only to name the provider; whether each vendor's brand
rules suit a public release is the user's decision before publishing.
