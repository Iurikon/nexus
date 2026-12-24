# Nexus live workspace

Implementation and test contract for the native Windows C++20 app. Document path
`docs/design/nexus-live-workspace.md`. Executor profile `EXECUTOR.md`. This
extends `docs/design/nexus.md` and uses the strips in `docs/design/art.md`.

The existing seams are `Session` at the app, `Engine` at the scheduler,
`TurnRunner` at provider execution, and `apply` at event replay. Keep their
depth. Deleting any would redistribute session persistence, scheduler rules,
provider protocol, or replay into callers. Use adapters at the process, account
probe and filesystem/console seams. Keep terminal and editor state together at
the app's workspace tools interface so the composer does not manage files,
console handles or dirty buffers. Keep floor input and animation in the floor
module so panel callers need only handle an intent.

## Shared contracts

### Provider and event interfaces

Additions below are in namespace `nexus`. Existing functions remain callable.
Use UTF-8 strings and existing path conversion helpers. All public app/engine
calls are serialized on the UI thread. Provider workers publish ordered data
through poll; only the UI thread applies events. Authenticated network calls
run on workers.

```cpp
// src/core/nexus/telemetry.h (providers)
struct TokenSnapshot {
  std::optional<std::int64_t> input_tokens, output_tokens;
  bool final = false;
};
enum class MeterState { unavailable, fresh, stale };
struct UsageWindow {
  std::string id, label;
  std::optional<double> used_percent;
  std::optional<std::int64_t> resets_ms;
  std::int64_t observed_ms = 0;
  MeterState state = MeterState::unavailable;
};
struct BalanceAmount { std::string currency, total; };
struct AccountTelemetry {
  std::string provider;
  std::optional<UsageWindow> short_window, weekly_window;
  std::vector<BalanceAmount> balances;
  std::optional<bool> balance_available;  // provider's is_available
  MeterState balance_state = MeterState::unavailable;
  std::int64_t balance_observed_ms = 0;
  std::string note;
  bool full_snapshot = false; // false: absent fields leave earlier data intact
  bool probe_failed = false;
};

// src/core/nexus/turn.h (providers; appended fields/default virtual methods)
enum class SteerOffer { submitted, unsupported, not_ready };
// TurnEventKind additions: steer_accepted, steer_retry, steer_uncertain,
// text_delta, tokens
// TurnEvent addition: TokenSnapshot tokens;
// TurnRequest addition: bool live_lead = false;
// TurnRunner additions:
virtual SteerOffer steer(std::uint64_t turn, std::string_view id,
                         std::string_view text);
virtual void refresh_account(std::string_view provider);
virtual std::vector<AccountTelemetry> poll_account();

// src/core/nexus/events.h (engine; includes telemetry.h)
// TurnPurpose addition: steer; wire name "steer".
// EventKind additions: steering_queued, steering_delivered, steering_acknowledged,
// steering_dropped, steering_uncertain, steering_unacknowledged, agent_report,
// text_delta, tokens.
// Event additions: std::uint64_t turn = 0; std::optional<TokenSnapshot> tokens;
// Message addition: std::string steering_id;
enum class SteeringState { queued, delivered, acknowledged, dropped, uncertain,
                           unacknowledged };
struct SteeringEntry {
  std::string id, body, provider, detail;
  SteeringState state = SteeringState::queued;
  std::uint64_t turn = 0;
};
struct AgentReport {
  std::uint64_t turn = 0;
  std::string provider;
  Report report;
};
// RunState additions: std::vector<SteeringEntry> steering;
//   bool live = false, viewing_history = false;
// AgentState additions: std::vector<AgentReport> reports;
//   std::map<std::uint64_t, TokenSnapshot> turn_tokens;
//   std::map<std::uint64_t, std::string> turn_providers;
// TranscriptEntry addition: std::int64_t seq = 0;
// Event addition: std::optional<Report> report;

// src/core/nexus/engine.h (engine)
bool Engine::steer(std::string_view text, std::string& id, std::string& error);

// src/core/nexus/session.h (engine)
bool Session::steer(std::string_view text, std::string& id, std::string& error);
bool Session::select_workspace(std::string_view path, std::string& error);
const std::string& Session::workspace() const;
const std::string& Session::workspace_error() const;
const std::vector<AccountTelemetry>& Session::account_telemetry() const;
```

`TurnRunner` defaults are unsupported, no-op and empty, respectively. A
submitted offer copies input immediately and produces exactly one resolution
with `ref=id` before that turn's single last `finished` event. Retry means
definite non-delivery. Uncertain means the transport could have accepted it.
Unsupported and not-ready produce no resolution. Retry once ready or use a
lead boundary after a definitive miss. Never write directly to a closed pipe.
Provider text deltas carry `ref` equal to a stable per-turn item/block id.
The eventual `text` with that ref replaces the accumulated display string,
with no duplicate transcript row. Legacy text with empty ref appends.
`tokens` replaces a single turn's snapshot. Missing dimensions are unknown,
explicit zero is measured, and terminal snapshots supersede provisional ones
field by field. A provisional dimension left at turn end remains partial.
Aggregate each dimension independently, saturate at INT64_MAX and label
partial if any started turn in scope lacks a final value for that dimension.
An aggregate with no reported samples is unavailable.

Persist additions in the existing `events.jsonl` using snake_case enum names
above. Existing `seq`, `time_ms`, `kind` and optional fields retain their
format. Emit numeric `turn` when nonzero. On `tokens`, serialize object
`tokens` with `input_tokens` and `output_tokens` (integer or null) and
`final` (boolean). Legacy `usage` remains additive and is used by old saved
runs and legacy fake runners. For new streams, snapshots are authoritative,
and any retained legacy usage events are excluded from token display for the
same turn. Attribute legacy events without a turn to the agent's latest
started turn where one can be identified. Old reports absent from history show
`Report unavailable`. Account data is memory-only and never enters history.

Steering events have `agent="lead"`, `ref` equal to the run-local id
`s1`, `s2`, ... and `text` respectively the submitted body, empty,
acknowledgment body, drop reason, uncertainty reason, or
`Lead did not acknowledge`. Set `provider` and `turn` when associated with
a lead attempt. Keep the original body across state transitions. Related
existing message records add `message.steering_id` only when nonempty.
`agent_report` carries agent id, provider, turn and `report` containing the
full existing report object (`status`, `summary`, `report`,
`files_changed`, `messages`, `verdict`, `findings`). Store every validated
task result including waiting reports, reviews with blockers and fixes.
Exclude repair failures and answers to incidental questions. Preserve the
full report within existing accepted provider result bounds, independent of
prompt excerpt and tool-result display limits. Replay uses file order, skips
bad lines and ignores orphan updates. Transcript entries keep the original
event sequence for cross-agent ordering; completing a text/tool entry retains
its original position. Set `live` from `run_started` until
`run_finished`; opening history sets `viewing_history=true` even after
synthetic cancellation of an interrupted run. Attach the actual provider
and numeric turn to `turn_started` and `turn_finished`; per-provider
run totals group those attempts by that provider, including after failover.

### Lead routing and scheduler

`steer` accepts into the *current run*, returning true, a nonempty id and
empty error. A rejected call clears id and returns one of
`No active run`, `Run is stopping`, `The steering message is empty`,
`Steering message exceeds 16384 bytes`, or
`Too many steering messages queued` (32 awaiting transport or disposition).
Trim for blank validation, preserve multiline body otherwise and redact known
keys before queueing or transport. Run completion and cancellation are
linearized by the engine's UI-thread operations. A call before the completion
commit is accepted even if a worker already exited. A call after cancellation
is requested while the run is busy returns `Run is stopping`; once ended it
returns `No active run`. The app retains the draft on rejection. No implicit
new run, restart, or cancel from the steering action. Apply and append accepted
events by the next `Session::update`; end events are always last.

For running lead turns, offer the oldest queued id to that exact turn promptly.
Allow one unresolved offer at a time; offer the next only when the prior one
resolves or is assigned to the next safe lead boundary. A definitive miss
remains queued. For transports that cannot guarantee target identity and
resolve a race with turn completion, leave queued until that boundary.
A successful transport offer produces `steering_delivered`. Boundary
delivery uses ordinary initial input and is recorded at dispatch. On
definite launch or start rejection, emit `steering_queued` again with the
original id and body, updating the existing row. If the
provider fails to run the initial input definitively, requeue that id on lead
failover; if application is uncertain, show
`Delivery could not be confirmed` and do not replay automatically. Keep
unacknowledged steering visible. A later valid acknowledgment for an
uncertain id in the same attempt resolves it. Preserve remap/takeover context
for already acknowledged instructions; never resend an ambiguous offer as a
new instruction. Cancel drops still-queued ids with `Run cancelled` and
preserves delivered history; irrecoverable end drops remaining queued ids
with `Lead unavailable`. When reopening an interrupted run, queued ids
become dropped with `Run interrupted`; delivered without a response becomes
unacknowledged. No work is dispatched from replay.

Extend only lead plan/report schema variants with a required property
`steering` whose value is an array (empty allowed) of objects with required
`id` (string), `ack` (nonblank string), `forward` (array of
`{"to":"t1","body":"..." }` objects, strings, body nonblank). Additional
properties are false in these new objects. Existing plan/report parsing still
accepts fixtures with the property absent as empty. Engine owns the variant
and validates the extension at the lead result seam before routing. Malformed
extension invokes the existing one-repair rule. Valid entries referencing
unknown, queued-only or already-acknowledged ids are ignored and produce
`Unknown or already handled steering id: <id>`. Process valid acknowledgments
in user submission order, first per id, then forwards in array order. Prompt
the lead in every lead turn to use these fields for steering, and to honor
existing access, review and task scope. Initial and in-turn delivery use
`[Nexus steering s1]\n<body>` as their input block (replace id); put multiple
boundary blocks in id order separated by two newlines. Show the ack in
Activity. A valid lead response without ack for an id delivered to it emits
`steering_unacknowledged`. The transport's acceptance is distinct from the
model's acknowledgment.

Forward via existing `info` mail with `from="lead"` and
`steering_id` set. A pending agent reads it in first work; an active or
waiting agent reads it at its next scheduler-issued turn, including safe
review and fix turns. Put steering mail in the existing messages section,
before task-specific instructions, with core role/access and review
constraints taking precedence. A finished task gets no new turn from a
forward; mail still pending when that task finishes is dropped with
`Recipient has finished`. An unknown recipient drops with
`Unknown recipient`. A forward cannot satisfy a question or authorize or
replace a reviewer fix.

- Planning: a Codex in-turn offer may shape the plan. If any inputs are still
  queued when a valid plan returns, defer plan publication, resume read-only
  with plan schema and the queued batch, and request a replacement plan.
  Apply only the final validated plan. Hold any accepted earlier plan
  forwards until task IDs exist; evaluate against the published plan. An
  empty final plan uses its reply. A failed plan retains existing repair and
  failure semantics.
- Running: a lead reply or repair already active can accept in-turn input.
  At the next safe lead boundary, attach a queued batch to a pending lead
  repair/reply if present, else schedule a read-only `steer` lead turn using
  report schema. This dedicated turn expects status `done`, and its result
  can acknowledge and send info, with no plan edits, question settling,
  writes or verdict changes. Lead work counts in `max_parallel`. While lead
  steering awaits routing, hold new non-lead dispatches, including a ready
  fix or review. Already active agents continue and free a slot normally.
  At saturation use the first freed slot, even if other agents still run.
  On lead failure, stop the steering dispatch gate once the attempt and any
  allowed reroute/repair resolve. Preserve baseline ordering for all
  non-steering turns, path locks, question limits and reviewer authority.
- Summarizing: attach queued work to the summary when ready. If a valid
  summary returns with queued work, defer run completion and resume summary
  with the batch and same read-only access. Accept in-turn steering where
  available. Use the existing local summary fallback on unusable final
  summary and show steering disposition. A plan or summary commit checks the
  queue again before emitting terminal state. Clear the dispatch gate on
  cancellation and finish only after existing turn shutdown handling.

## providers

Own `src/core/nexus/{process,turn,cli_runner,telemetry}.h` and corresponding
implementations (including new private provider adapter files under
`src/core/`). Test-writer paths `tests/test_{cli_runner,process,provider_live}.cpp`,
`tests/fixtures/`, `tests/fakes/`. Provider adapter owns child process
launch/cleanup, wire messages and normalization. The scheduler calls
`TurnRunner`; it knows no protocol names or account credentials. Retain the
existing read/write restrictions, sanitized environments, schema handling and
single finished event. Behavior change is incremental account, steering and
token output, and streaming assistant text, with the old parsers and
one-shot command routes preserved for fallback.

### Installed evidence and routes

- Installed Claude Code `2.1.357` reports stream-json input/output,
  `--include-partial-messages`, `--replay-user-messages` and
  `--json-schema`. Existing `tests/fixtures/claude_plain.jsonl` from that
  version includes `rate_limit_event.rate_limit_info.unifiedWindows`;
  DeepSeek's capture has regular Claude envelope usage. Anthropic documents
  streaming input with `priority:"next"` which can start a separate
  response at the finish race, and `priority:"now"` which can interrupt.
  Use the existing one-request Claude/DeepSeek transport in this release
  with `--include-partial-messages`; it returns unsupported for in-turn
  steering and Nexus dispatches at the next lead boundary. An stdin echo
  alone is insufficient to tie steer acceptance to the active structured
  result. [CLI reference](https://code.claude.com/docs/en/cli-reference)
  [Agent SDK input and priority](https://code.claude.com/docs/en/agent-sdk/typescript#sdkusermessage)
- Installed Codex `0.180.0-alpha.5.1` exposes `app-server --listen stdio://`.
  Its generated v2 schema includes `turn/steer` with `expectedTurnId` and
  optional `clientUserMessageId`, `thread/tokenUsage/updated`,
  `account/rateLimits/read` and `account/rateLimits/updated`. It also
  exposes the existing `exec --json` route. The installed version and schema
  were checked offline. Live authenticated responses and a real steer were
  not exercised for this design. [Codex App Server](https://developers.openai.com/codex/app-server)
- DeepSeek exposes authenticated `GET https://api.deepseek.com/user/balance`.
  Use the configured DeepSeek key resolution, send `Authorization: Bearer
  <key>` only to that HTTPS origin, disable redirects, limit body to 64 KiB,
  time out within 10 seconds, and parse `is_available` and
  `balance_infos[].{currency,total_balance}`. Keep decimal strings by
  currency. Ignore granted/topped-up breakdowns for display. Other
  Claude-compatible providers get no DeepSeek account probe. Enable this
  probe only for id `deepseek` whose configured service base URL is HTTPS
  at exact host `api.deepseek.com` on its default port. [DeepSeek user balance](https://api-docs.deepseek.com/api/get-user-balance/)

### Codex transport

Prefer the official App Server adapter for Codex turns when the installed
server can enforce Nexus constraints. Spawn over stdio in the existing job
object with sanitized provider environment. One subprocess per active turn
is sufficient, with Codex threads resumed by their returned id. Use
`--disable multi_agent_v2 --disable apps -c agents.enabled=false`.
Use an initial offline compatibility check and the desktop audit below to
verify that configured or resumed threads expose no agent-spawn tools.
Use the existing exec adapter when App Server support or constraint parity
is unavailable before a turn starts; never restart via exec after a start
could have been accepted. Keep exec resume and legacy fixtures working.

Write newline-delimited v2 JSON-RPC objects (no `jsonrpc` member), use
monotonic ids per process, correlate responses and thread/turn notifications,
and ignore unrelated notifications:

1. Send `initialize` with `params.clientInfo={"name":"nexus","title":"The Nexus","version":"1"}`,
   then `initialized` with no id. `thread/start` uses `cwd`,
   `approvalPolicy:"never"`, `sandbox:"read-only"` or
   `"workspace-write"`, and optional configured `model`.
   `thread/resume` uses the same fields plus `threadId`; keep thread
   settings isolated to that child. No thread id is taken from arbitrary text.
2. Send `turn/start` with `threadId`, `cwd`, `approvalPolicy:"never"`,
   `input:[{"type":"text","text":"<prompt>"}]`, `outputSchema` as a JSON
   object, optional `model` and `effort`, and
   `sandboxPolicy:{"type":"readOnly","networkAccess":false}` or
   `{"type":"workspaceWrite","writableRoots":["<workspace>"],"networkAccess":false}`.
   Decline any server request for approval (command/file approval decision
   `decline`); reject other unsupported interactive requests with JSON-RPC
   error `-32601`. Preserve existing path ownership and read-only turns.
3. Offer only when a live lead has a confirmed active provider turn id.
   Send `turn/steer` with `params:{threadId,expectedTurnId,input:[{"type":"text","text":"<steering block>"}]}`.
   Accept only a correlated response `result.turnId == expectedTurnId`.
   Method unsupported (`-32601`) or explicit server rejection confirming no
   append, including a stale turn, is retry. A write followed by loss of the
   response, mismatched returned id, or timeout is uncertain. On
   `turn/completed` await any outstanding steer response up to 2 seconds,
   then resolve uncertain before publishing finished. Never use interrupt
   for steering. On explicit Cancel send `turn/interrupt` with
   `threadId,turnId` if known and enforce the existing job cleanup deadline.
4. Map `item/agentMessage/delta` (`itemId,delta`) and
   `item/completed` (`item.type="agentMessage", item.id, item.text`) to text,
   and `item/started`/`item/completed` command, file-change and tool items
   to existing tool events. Use the last final agent message for structured
   result on `turn/completed` with `turn.status="completed"`; map
   `interrupted` to cancelled and `failed` to the existing outcomes using
   `turn.error`. Extract result before normal display truncation.

Extend `src/core/nexus/process.h` with overload
`ProcessExit run_process(const ProcessSpec&, std::stop_token,
const std::function<void(std::string_view)>&, ProcessInput&);`
and `class ProcessInput` with default constructor, destructor,
`bool write(std::string_view bytes);` and `void close();`. The input
queue is thread-safe, FIFO and bounded to 1 MiB, returning false for closed
or full; write success means queued locally. In the overload, write
`stdin_text` first and keep stdin open until drained close, exit or stop.
Retain the existing overload's EOF, line framing, job teardown, stdout/stderr
draining and timeout semantics. The app Terminal uses its own ConPTY adapter.

### Telemetry seams

In `src/core/nexus/cli_runner.h`, add
`std::vector<UsageWindow> parse_claude_windows(std::string_view line,
std::int64_t now_ms);`,
`std::vector<UsageWindow> parse_codex_windows(std::string_view line,
std::int64_t now_ms);` (accept the full response or notification envelope),
and `std::optional<AccountTelemetry> parse_deepseek_balance(std::string_view body,
std::int64_t now_ms);`. Add an optional final constructor parameter
`AccountHttpGet http={}` to `CliTurnRunner(Config, HostEnv)` with
`using AccountHttpGet = std::function<HttpReply(std::string_view url,
std::string_view bearer, std::stop_token)>;` and
`struct HttpReply { int status=0; std::string body; };`. Production uses
WinHTTP and tests pass an in-memory adapter. Stop/destruction also cancels
balance workers. Session creates an account runner at startup and replaces
it on saved settings changes; live execution runner can publish Claude and
Codex passively observed snapshots through the same seam. Merge in Session
by provider and observation timestamp; ignore older data and data from retired
settings generations. Do not copy secret strings into account snapshots.

- Claude subscription: consume `type:"rate_limit_event"`,
  `rate_limit_info.rateLimitType`, `utilization` (fraction), `resetsAt`
  (Unix seconds), and optional observed `unifiedWindows.five_hour` and
  `.seven_day` with the same utilization/reset fields. Prefer validated
  per-bucket data, then the flat event for its own matching bucket only.
  Labels `5-hour limit`, `Weekly limit`. The extra observed wire fields
  are optional and version-tolerant. API-key/compatibility services have
  no subscription meter. No auth file scraping, unofficial OAuth requests
  or billable refresh turn. Missing data shows `Updates when Claude reports usage`.
  [Anthropic CLI label](https://code.claude.com/docs/en/changelog)
  [Anthropic SDK rate-limit types](https://github.com/anthropics/claude-agent-sdk-python/blob/main/src/claude_agent_sdk/types.py)
- Codex: use `account/rateLimits/read` on startup, Refresh, and after the
  last active turn for that provider settles; coalesce in-flight lookups.
  Use the same initialize handshake on a short-lived account-only server,
  with no thread or model turn. `account/rateLimits/read` takes no params.
  Parse `result.rateLimitsByLimitId.codex` first, then
  `result.rateLimits` only for limit id `codex`. For
  `account/rateLimits/updated` use the same fields under `params`.
  Parse `primary` and `secondary` by `windowDurationMins` (10080 is
  weekly; positive and less than 10080 is short, use the shorter when two short values
  exist). Use `usedPercent` as percent and `resetsAt` as Unix seconds.
  Buckets with unknown duration cannot be assigned a window. Window label
  `5h limit` for 300 minutes and `Weekly limit` for 10080, matching
  Codex's status rows. For other periods use the provider's duration label
  with ` limit`, such as `15m limit` for 15 minutes. Keep limit group
  names separate from duration labels. Missing data shows `Unavailable`.
  [Codex status row labels](https://github.com/openai/codex/blob/main/codex-rs/tui/src/status/rate_limits.rs)
- DeepSeek refresh at startup, Refresh, and completion of the last concurrent
  DeepSeek turn. Preserve each returned `USD` or `CNY` total string,
  validate decimal text and keep provider order. False `is_available`
  adds `Balance insufficient for API calls`, even if totals exist.
- Meter data older than 5 minutes or at/past its reported reset is stale.
  Fetch failure marks the last value stale with its observation time, or
  unavailable without a value. Missing buckets do not overwrite known data
  from a partial notification. Explicit null/unsupported from a successful
  full probe, account/profile changes, or disabled provider clear the
  corresponding data. Never invent zero consumption after reset. Valid
  provider utilization can be zero; reject out-of-range values and invalid
  timestamps independently, and render each known field. The UI can keep
  refreshing while a run is active. Enforce one read per provider per 10
  seconds with one trailing refresh for a completion/Refresh that arrives
  during the interval. Use a monotonic clock for worker scheduling.
- Claude/DeepSeek partial stream: read `stream_event.event` message start
  and usage deltas, and completed `assistant.message`; deduplicate by
  message id and use snapshots for growing output. Claude input is
  `input_tokens + cache_creation_input_tokens + cache_read_input_tokens`;
  include only explicitly reported cache values. Count per-message totals
  across tool loops; final `result.usage` overrides per-turn provisional
  totals. For DeepSeek use data from its compatible response and suppress
  the CLI's estimated cost. Parsing deltas must exclude analysis/thinking
  blocks and retain tool progress and result events. Initialize from
  `message_start`, including for streams that only emit terminal usage.
- Codex App Server: use per-thread cumulative `tokenUsage.total.inputTokens`
  and `outputTokens` differences from the previous verified thread total;
  within a new thread zero is the baseline. For a resumed thread with unknown
  baseline, first `total - last` may establish it only if the adapter can
  establish that it is the first model usage update of this turn, otherwise
  leave that turn unknown. Obtain a retained baseline from the previous
  completed turn on the same thread when available and reject regressions.
  `last` can represent a model call and is not the turn aggregate. Cached
  and reasoning breakdowns are already included in their respective totals.
  Freeze the last valid turn snapshot at confirmed completion or leave it
  partial on interruption. Exec fallback reads `turn.completed.usage` and
  reports tokens on completion only.

### Providers done checks

- Fake v2 server starts `T/7`; `steer(41,"s1",block)` emits the one
  `turn/steer` with expected id `7`. A matching result emits
  `steer_accepted(ref=s1)` before `finished`; stale rejection emits
  `steer_retry`; a disconnect after write emits `steer_uncertain`. No
  interrupt, new turn or exec child follows the offer. Approval requests
  decline and a fake unsupported server selects exec before dispatch.
- Feed output `"he"`, `"llo"`, canonical `"hello"` with one item id.
  Expect a single logical `hello` entry. With Claude usage `2+3+5` input
  and output snapshots 1 then 4, final usage `10/4`, expect `10/4`,
  once. Duplicate message and thinking events do not add visible text or
  tokens. Codex baseline `100/10`, totals `110/12` then `122/17` yield
  `10/2` then final `22/7`. Missing or malformed counters are unknown;
  explicit zero is shown.
- Claude `unifiedWindows` values .25/.60 at epoch seconds 18000/604800
  yield `5-hour limit` 25% and `Weekly limit` 60%, reset milliseconds
  18000000/604800000. Flat `five_hour` without utilization has no percent.
  DeepSeek transport yields no Claude quota even if compatible output
  includes such an event. Codex primary 300 minutes/25% and secondary 10080
  minutes/60% yield `5h limit` and `Weekly limit`; swapping slots gives
  the same classification. Primary 15 minutes labels `15m limit`.
- Fake balance `{"is_available":false,"balance_infos":[{"currency":"CNY","total_balance":"0.00"}]}`
  yields `CNY 0.00` and the insufficient indicator. A subsequent fake 401
  yields stale `CNY 0.00`; 401 on a fresh instance yields unavailable.
  Assert exact URL/bearer in fake, one trailing refresh after concurrent
  completion, no key in persisted outputs.
- Fake duplex child emits a line before reading and echoes two queued JSONL
  messages in order, while emitting stderr. Closing stdin ends it. Explicit
  stop also closes a grandchild holding stdout. **Inspect** actual Windows
  Codex tool availability for new and resumed App Server threads with user
  multi-agent settings enabled. Confirm neither can spawn and both retain
  the requested sandbox and no-approval policy.

## engine

Own `src/core/nexus/{engine,events,session,plan,config}.h`, their
implementations and `src/core/demo.{h,cpp}`. Test-writer paths
`tests/test_{engine,events,session,config,plan,live_workspace}.cpp`.
Use the `Engine::steer`, `Session` and event interfaces in Shared
contracts. The scheduler module owns allowed dispatch, routing and state
transitions; Session owns the disk seam, selected workspace, settings and
account polling. Extend `SessionOptions` with
`std::function<std::unique_ptr<TurnRunner>(const Config&, const HostEnv&)>
make_runner;` (empty uses existing CLI/demo defaults). Tests can create
distinct account and execution adapters against a temp `HostEnv`. Demo
continues to use deterministic in-memory data without provider/network calls,
persistence or shell launch.

- Use `Config::last_workspace` and the existing atomic config save. Normalize
  and validate the absolute existing folder using Windows path semantics,
  resolving final folder identity and case-insensitive aliases. Store its
  canonical UTF-8 path. Startup restores only a currently usable folder.
  When a stored folder is missing, `workspace()` is empty and
  `workspace_error()` is `Last workspace is unavailable`; keep the stored
  path until explicitly replaced. Use `Choose a workspace folder` for
  invalid selections and `A run is active` during a run. Re-selecting the
  current valid folder is an idempotent success. If persistence fails,
  keep the prior selection and return `Could not save workspace selection`
  with the config detail accessible via `workspace_error()`. Avoid
  overwriting settings if the initial read was locked. `Session::save_config`
  preserves Session's current stored selection, even from a stale draft.
  Selection writes no run history.
- Existing external `Session::submit` callers can still pass a workspace.
  An empty field uses the selected workspace. For an explicit different path,
  validate the path and persist the selection on accepted submission. Keep
  legacy direct submission usable when settings are locked or unwritable:
  use the validated folder for that run, show
  `Could not save workspace selection`, and leave the settings file untouched.
  The app always opens the folder with `select_workspace` before submitting.
  Opening history never switches the
  selected workspace. Continue uses the stored conversation workspace,
  and `can_continue()` requires it to match the currently selected folder
  and remain usable. Use that conversation's provider and workspace even
  with a different history run on screen. This removes cross-workspace
  implicit continuation. During a run selection is locked to the run folder
  and restored tools stay there. Demo ignores real workspace selection and
  returns `Not available in demo mode` for the selection call.
- Persist steering, reports and progress in the existing append/apply path,
  including redaction before display or append. Preserve older logs and
  current interrupted-run recovery. Show the existing unsaved-run notice
  if appending fails. Keep full report versions in chronological order across
  task status changes and review reopen. Account probes run through their own
  worker adapter and do not consume execution slots. Track active counts
  and the last completion independently of the selected history run.
- Existing behavior changes: busy-only cancellation is joined by live
  steering; workspace selection persists on open rather than only on submit;
  conversation continuation requires the selected workspace; reports and
  in-flight progress survive history replay. Existing messages, path
  ownership and reviews retain their rules.

### Engine done checks

- Fake time and turn ids: start Codex plan, accept `Use CMake` as `s1`,
  then `Keep logs` as `s2`. First offer targets the exact current lead
  plan id; second follows its response. A plan with
  `steering:[{"id":"s1","ack":"Using CMake","forward":[{"to":"t1","body":"Use CMake"}]}]`
  publishes `s1` acknowledged, `s2` unacknowledged, and `t1` gets exactly
  one delivered lead info message with `steering_id="s1"` in first work.
  No cancelled turn and one `run_started`. Bad extension produces one repair;
  a forward to `missing` is visible as dropped with `Unknown recipient`.
- Fake Claude plan starts, queue `Skip tasks`, first valid answer has a
  task, second valid plan replies `No tasks needed`. First plan dispatches
  no agents; second read-only plan sees `[Nexus steering s1]\nSkip tasks`
  and run ends with that exact reply. An unsupported Codex exec transport
  does the same. A definitive steer rejection at the plan/summary race
  keeps the id queued; a lost acknowledgment yields uncertain with no
  duplicate send.
- With `max_parallel=2`, two active agents and a third ready, queue `Use
  Debug`. On the first completion (the second agent still runs), next
  start is read-only lead `steer`. Its forward to the ready agent is in
  that agent's first prompt. Forward to an already done agent becomes
  dropped with `Recipient has finished`; a forward to a running agent that
  later has a legitimate `continue` is delivered there. Verify maximum
  observed active turns is two and overlapping writers still never run
  together. Drive a reviewer blocker through fix and review; no extra fix
  or review is caused by forwarded steering, and blocker precedence remains.
- With summary active on Claude, queue `Include failed checks`, complete
  first summary with `old`, second with `new`. Expect one final summary
  `new`, one run end. Immediately following terminal pump,
  `steer` returns false, empty id and `No active run`. A submission
  immediately before terminal processing is accepted and resolved in the
  summary path. With cancel first, returns `Run is stopping` until
  cancellation completes. A still-queued `s1` becomes dropped with
  `Run cancelled` before the last `run_finished`.
- If lead A becomes limited and lead B takes over, definite undelivered
  steering reaches B with the same id; acknowledged items appear as
  context only. Serializing/replaying an interrupted stream retains
  the initial body, turns an unresolved queued id into dropped with
  `Run interrupted`, and does not start a child. A registry-only secret as
  a substring of steering or report is replaced by `[redacted]` before
  persistence or model input.
- Save `t1` report `Initial full report`, mark done, receive a review
  blocker, then save `Full fix report`. Immediately following reactivation
  and before fix, the first report remains visible; after reopening history
  records are exactly those two in order. Force a missing line and replay
  later valid entries; no crash and full available reports preserved.
- Select scratch folder A, destroy Session with zero submissions, restart:
  `workspace()==A`, empty history. Select B, save a settings draft created
  under A, reopen history from A, restart: B remains selected and Continue
  stays unavailable for A. Delete B then restart: empty selection and
  `Last workspace is unavailable`. Locked config during switch leaves
  the old selection and contents intact. Demo creates no workspace settings.

## panels

Own `src/app/{panels,windows,agent_windows}.{h,cpp}`. Test-writer paths
`tests/test_agent_windows.cpp` and desktop checks in
`tests/nexus-live-workspace-smoke.md`. Panels is the composition seam
between Session, FloorView and WorkspaceTools, including command intent,
dirty-workspace navigation and ImGui focus. App render code calls it as
before. Consume Shared contracts and the Floor and Tools interfaces below.

```cpp
// src/app/agent_windows.h, namespace nexus::app
std::string provider_work_text(const RunState&, std::string_view provider);
std::string usage_reset_text(const UsageWindow&, std::int64_t now_ms);
std::string agent_tokens_text(const AgentState&);
bool select_activity_view(std::string_view agent, const RunState&,
                          std::string& selected);
```

- Keep the `Command` window with tabs `Prompt` and `Terminal`. Keep
  separate prompt and steering drafts. Idle primary action is `Start`,
  active primary action is `Send to lead` with a separate `Stop`. The
  button and Ctrl+Enter dispatch the intent captured when drawn. Reject a
  stale racing send as a steer and retain its draft. Workspace and lead
  selectors are locked while busy. Disable send on `Stopping...`. Prompt
  keyboard shortcuts are scoped to Prompt focus, including its multiline
  field, and do not fire in Terminal, Code Editor or a modal. Selecting the
  workspace folder commits through Session immediately after the dirty
  decision; typed paths commit with Enter or `Open`, never on a partial edit.
- Reuse the Output panel for `Activity`; retain filtering, follow-tail and
  full scrollback. If the user scrolls up or filters, incoming output does
  not steal scroll. Include steering events and routing states, ordered by
  run sequence (old rows without sequence use time/agent/index as before).
  Labels `Queued`, `Delivered`, `Acknowledged`, `Dropped`,
  `Delivery uncertain`, `Unacknowledged`. Show the original content,
  current lead provider on delivery, and the acknowledgment or reason.
  Existing Subagents window shows active items including provider, elapsed
  time, action and token counters. Selecting a desk/agent focuses Agent
  details with `Reports`, last validated report selected and all saved
  versions accessible. A bubble action opens Activity filtered to its agent.
- Provider status uses current live `turn_active` and provider id.
  `Working` while a provider has any active turn, including planning,
  summary and steering. Otherwise show existing availability/discovery
  text. A stale historical run never produces Working. Present `Run tokens`
  as reported values, independently of `Account usage` and
  `Remaining balance` and never estimate from text length. Show
  `Unavailable` for wholly absent information, `Partial` for
  incomplete aggregate, and `Updates on completion` on a running turn
  with a completion-only transport or without a reported sample.
  Numeric token text uses plain decimal `<I> in, <O> out`, with unknown
  dimension rendered `—`.
- Render account rows with the adapter label, one decimal percent (for
  example `25.0% used`), and calculated remaining time. For a known reset
  round positive milliseconds up to whole seconds and format
  `Resets in <H>h <MM>m <SS>s` using total hours; at/past reset use
  `Awaiting reset update`. Missing reset shows `Reset unavailable`.
  Stale values show `Stale` and their observation timestamp in local time
  using `YYYY-MM-DD HH:MM`. Provide `Refresh` using
  `Session::refresh_providers()` without blocking. Balance rows read
  `<currency> <total>`. A provider with missing window shows
  `Short-window usage unavailable` or `Weekly usage unavailable`.
- Add View > `Code Editor` and draw its dockable window through WorkspaceTools.
  Keep the existing docking startup and layout restore. Route explicit editor
  close, workspace switch and app exit through the Tools guard. If exiting
  during a live run, complete existing close confirmation before cancelling
  the run, and resolve dirty editor state before committing exit. Cancel
  either dialog leaves the run and workspace active.
- Behavior changes: Command offers live send and tools, Output becomes
  Activity, providers gain live status/account meters, and details expose
  saved reports. No idle Start shortcut fires from other tabs.

### Panels done checks

- Pure model: two active live agents on `claude` gives `Working`;
  clearing one preserves it; clearing both or `run.live=false` returns
  empty status override. A final `22/7` yields `22 in, 7 out`; no
  samples yields `Unavailable`; one missing output yields
  `22 in, — out (Partial)`. Report labels are distinct from account rows.
- `resets_ms=3661001` and `now_ms=1` gives
  `Resets in 1h 01m 01s`; equality gives `Awaiting reset update`; null
  gives `Reset unavailable`. Activity selection with valid `t1` returns
  true and sets it; unknown `x` returns false and leaves selection intact.
- **Inspect** with a delayed fake run: Send `use Debug` via Ctrl+Enter
  in Prompt. See `Queued` then `Delivered` and the lead's exact
  acknowledgment while another agent still runs. Switch to Terminal and
  press Ctrl+Enter; no new run or steering entry. Force cancellation race
  and verify retained draft. Observe the provider status change on the
  first turn and clear only on its last completion. Scroll Activity up,
  inject another event, and confirm the scroll position remains.
- **Inspect** Tools surface at 1280×720 and 1920×1080 with a saved layout.
  Terminal and editor receive their own keys; stopping remains available
  in Prompt. A fake stale 25% meter retains 25% with `Stale` and timestamp.

## floor

Own `src/app/{floor_model,floor_view}.{h,cpp}`. Test-writer paths
`tests/test_floor_model.cpp` and floor section of desktop checks.
The floor model is the no-window seam for animation pose and hit testing.
FloorView owns projection, clipping, z-order, pointer and expansion state.
Consume `RunState`/reports from Shared contracts. Never touch scheduler state
or move/remove assigned desks.

```cpp
// src/app/floor_model.h, namespace nexus::app
struct DeparturePose { bool visible; float rise_px, opacity; };
DeparturePose departure_pose(const AgentState&, bool viewing_history,
                             std::int64_t now_ms);
struct BubbleHit { std::string agent; Vec2 min, max; };
std::optional<std::string> bubble_at(const std::vector<BubbleHit>& back_to_front,
                                    Vec2 pointer);
// src/app/floor_view.h
struct FloorAction {
  enum class Kind { none, desk, bubble } kind = Kind::none;
  std::string agent;
};
FloorAction FloorView::draw(const RunState&, const Config&, std::int64_t now_ms,
                            std::string& selected);
```

Non-lead agents with status `done` and no active turn play the existing
`agent_<role>_done` strip once following any current talk pose
(`sprite_elapsed` and existing talk timing). Hold their desk footprint
and renderer draw order. After the 800 ms strip, rise linearly 48 world
pixels and fade linearly to transparent in 700 ms. At 1500 ms hide sprite
and show persistent completed-desk affordance. A done non-lead in history
is already absent. Lead and failed/skipped/cancelled agents retain baseline
poses. A reactivated author immediately reappears at the same desk when
status leaves done or a turn starts; a subsequent done gets a fresh
departure. No new art or moving through walls/desks is required.

Use latest visible assistant text or delivered message as the bubble
preview, clipped with an ellipsis and suppressed when blank. Never display
raw tool JSON or model reasoning. Bubble hit rectangles use the current
projected and clipped rect. Last drawn wins overlap; bubble hit beats desk
hit; pan drag and click on empty space retain existing semantics. Clicking
collapsed bubble expands it in place with wrapped scrollable full text and
returns a bubble intent; clicking again collapses it. Persist expansion in
the view only, keyed by agent and entry sequence, until new utterance,
selection elsewhere or run change. Bubble content stays within the floor
viewport and consumes wheel input while scrolled so it does not zoom the
room. Click a completed desk to return desk intent and open the Agent
Reports view. A keyboard alternative is selecting the same agent in the
Subagents/Tasks windows.

### Floor done checks

- With done since `10000`, no talk or turn, a non-lead in the current view
  (`viewing_history=false`) is visible at
  `10800` with rise `0`, opacity `1`; at `11150` rise `24`,
  opacity `0.5`; at `11500` hidden. Same agent in history at `10000`
  is hidden immediately. Toggle to running at `11501` and it is visible
  at its original desk. Lead done remains visible; a failed author never
  receives the done departure.
- Rectangles A `[0,0)-[20,20)` and front B `[10,10)-[30,30)` return B
  at (12,12), A at (5,5) and none at (30,30), with inclusive minima and
  exclusive maxima. No hit outside the clipped floor. **Inspect** bubble
  expansion during a busy run, z-order after pan/zoom, long multiline text,
  and ability to select departed desks in live and historical views.

## tools

Own `src/app/workspace_tools.{h,cpp}` (state/model), new
`src/app/{terminal,terminal_view,editor_view}.{h,cpp}` as needed, and
root `CMakeLists.txt` plus `cmake/dependencies.cmake` only if a dependency
is required. Test-writer paths `tests/test_workspace_tools.cpp`,
`tests/test_terminal.cpp`, `tests/fakes/fake_console.cpp` and desktop
checks. Add non-window tools code to `nexus_ui` and view code to the native
executable. Link `winhttp` for `nexus_core` for the provider's balance
adapter. No need to edit `main.cpp`, Panels, floor or orchestration files.
The Tools module owns ConPTY/VT and editor state. The Panels seam passes the
committed workspace and draws the Terminal tab and standalone Editor.

```cpp
// src/app/workspace_tools.h, namespace nexus::app
enum class DirtyChoice { save_all, discard, cancel };
enum class ToolResult { ok, needs_decision, cancelled, error };
struct EditorDocument { std::string path, text; bool dirty = false; };
class WorkspaceTools {
 public:
  explicit WorkspaceTools(bool enabled = true);
  ~WorkspaceTools();
  ToolResult resolve_dirty(DirtyChoice, std::string& error);
  bool has_dirty() const;
  void set_workspace(std::filesystem::path); // only after guard and Session success
  ToolResult open_file(std::string_view relative, std::string& error);
  bool edit_file(std::string_view relative, std::string_view utf8);
  ToolResult save_file(std::string_view relative, std::string& error);
  ToolResult close_file(std::string_view relative, std::optional<DirtyChoice>,
                        std::string& error);
  const std::vector<EditorDocument>& documents() const;
  void draw_terminal();       // current Command tab, called only when selected
  void draw_editor(bool& open); // standalone dockable window; close uses guard
};
// src/app/terminal.h
struct TerminalSize { int cols, rows; };
struct TerminalSpec { std::filesystem::path cwd, exe; std::vector<std::string> args; };
enum class TerminalPhase { stopped, starting, running, exited, failed };
struct TerminalUpdate {
  TerminalPhase phase;
  std::string output, error; // incremental UTF-8 VT bytes and status error
  std::optional<int> exit_code;
};
class Terminal {
 public:
  Terminal();
  ~Terminal();
  bool start(const TerminalSpec&, TerminalSize);
  bool write(std::string_view bytes);
  void resize(TerminalSize);
  TerminalUpdate poll();
  void stop(); // async request; destruction joins
};
class TerminalScreen {
 public:
  explicit TerminalScreen(TerminalSize);
  void feed(std::string_view);
  void resize(TerminalSize);
  std::string line(int row) const; // visible grid text, no trailing padding
};
```

- Terminal starts lazily when the Terminal tab is shown for an open
  workspace. One live shell per current workspace, kept when changing
  tabs or closing/reopening the editor. On workspace switch terminate
  the previous shell/tree and clear its scrollback; start the next shell
  lazily with the new workspace as cwd. Same canonical path retains the
  shell. App shutdown stops it. Shell executable is system
  `WindowsPowerShell\v1.0\powershell.exe` under the system directory
  with `-NoLogo -NoProfile`, resolved to an explicit path. This is the
  user's interactive shell with user permissions. It receives keyboard
  input solely from the user; no model, prompt or provider message is
  forwarded into it. No shell is started in demo. Empty workspace shows
  `Choose a workspace folder`. On exit show `Terminal exited (code N)`
  and `Restart terminal`; start failure shows `Could not start terminal`.
- Use native `CreatePseudoConsole`, process attributes and job cleanup, with
  independent workers for blocking input/output. Serialize queued input;
  preserve bytes split across reads and drain output during shutdown.
  Resize by character-cell dimensions from the tab via
  `ResizePseudoConsole`. Interpret UTF-8, CR/LF, backspace, cursor motion
  and erase, scroll, SGR colors, alternate screen, cursor visibility and
  bracketed paste. Retain up to 5,000 scrollback lines and 1 MiB pending
  output; apply backpressure while continuing to drain on shutdown.
  Support typed and pasted Unicode, arrows, Home/End, Delete, Enter,
  Backspace, Tab, Ctrl+C (interrupt without a selection), keyboard focus,
  selection copy and scroll. Handle unsupported VT commands by skipping
  their framed bytes; remote title/clipboard sequences cannot change app
  metadata or the user clipboard. [Windows ConPTY](https://learn.microsoft.com/en-us/windows/console/creating-a-pseudoconsole-session)
- File editor: use a workspace-relative file tree with lazy traversal,
  single instance of each canonical file, editable UTF-8 files up to
  2 MiB, and dockable `Code Editor`. No implicit file creation. Resolve
  final path at open and save and enforce containment under the canonical
  workspace by whole components with Windows case semantics. Reject
  absolute or parent escapes, alternate streams, directory/reparse aliases
  that resolve outside, and device paths. Revalidate destination against
  file identity and original bytes before replacement, with existing
  no-sharing rules or guarded handles to prevent stale saves. New external
  edits (including agent writes) cause `File changed on disk` and require
  explicit reload/discard before retry. Use same-directory temporary file,
  flush, atomic replacement and temp cleanup on errors. Preserve UTF-8 BOM
  and the file's line endings; a mixed-line-ending file retains unchanged
  lines' endings and uses its first ending for inserted lines. Reject NUL,
  invalid UTF-8 and oversized files. Show `File is not editable UTF-8 text`
  or `File exceeds 2 MiB`; for non-files or rejected destinations use
  `File is outside the workspace` or `Could not open file` as applicable.
  A write I/O failure returns `Could not save file` and keeps the buffer
  dirty. Ctrl+S saves only the current editor tab. Label modified tabs with
  `*` and show unsaved guard choices `Save`, `Discard`, `Cancel`
  for tab closure and `Save All`, `Discard`, `Cancel` for workspace or app.
  When switching workspaces, keep dirty buffers until Session's switch
  succeeds if the user chose Discard. Close tools state only after that
  commit. Save All failure aborts navigation and leaves failed files dirty;
  earlier successful saves remain committed. Cancel preserves buffers,
  terminals and selected workspace.
- `resolve_dirty` is the reusable exit/switch guard: `save_all` saves dirty
  docs in tab order; `discard` approves leaving but physical discard occurs
  on successful `set_workspace` or closure; `cancel` returns cancelled.
  For closing a single tab, `nullopt` on a dirty file means needs_decision.
  On new workspace close tabs and old terminal; only the folder and existing
  ImGui layout persist across restart. Use a reusable editor UI behind the
  model seam. Deleting the Tools module would move encoding, save conflict
  and ConPTY lifecycle logic into multiple ImGui windows.
- Existing behavior changes: new Terminal and Code Editor actions, layout
  and focus, and guards on workspace change and exit when edits exist.

### Tools done checks

- Fake console launches in scratch `A`, receives `"č\r"` and emits
  `"cwd=A:č"`; write and read continue across draws. Change size from
  80×24 to 100×30; child reports 100×30. Stop (including child with
  descendant) and reap it. Launch in `B` and verify cwd B. Feed screen
  chunks `"abc\r"`, `"Z"` and split UTF-8 `č`; line 0 is
  `Zčc`. Erase with `CSI 2K` yields empty row. Test alternate screen
  restore plus ignoring VT clipboard OSC.
- Scratch `src/a.txt` initially `BOM + "one\r\n"`; edit to
  `"two\n"`, expect dirty, then save yields bytes
  `BOM + "two\r\n"` and clean. External replacement with `"external"`
  before Save returns `File changed on disk`, preserves both contents.
  Refuse `../out.txt`, `a.txt:stream` and a junction going outside. A
  binary file with NUL returns the specified UTF-8 error. Case alias
  `SRC/A.TXT` resolves to the same tab.
- Close a dirty tab without choice gives needs_decision; Cancel leaves
  edits, then Discard closes and original bytes remain. Force Save All
  error via a locked target; verify workspace and terminal unchanged and
  failed tab still dirty. If workspace save fails after a Discard decision,
  original dirty tabs remain. On committed switch the old terminal
  exits and tabs close. **Inspect** repeated switches, PowerShell completion
  and Ctrl+C on `Start-Sleep -Seconds 30`, paste and editor docking.

## Test order and completion

1. Providers and engine agree on the shared headers first and publish
   them independently by file ownership. Floor, tools and panels can
   start once the signatures above are fixed. Panels links after Tools
   and FloorView export their entry points. Tests may write against this
   document before implementations exist. Coordinate target and Windows
   link changes with tools, which owns CMake.
2. Tests uses doctest, fake children, recorded streams, fake account HTTP,
   a stepped clock and temporary workspace/data roots. No real provider
   calls or reading user credentials. Add one end-to-end fake session:
   Codex plan fans out to Claude and DeepSeek; queue steering at saturation,
   receive/forward on freed slot, exercise a blocked review and fix, then
   verify replay retains the same final reports and disposition. Expected
   checks include one run, no steering cancellation, two parallel slots at
   most, exact forward body in the next eligible turn, no duplicate counters,
   and no credential in history. Configure with the profile's Visual Studio
   CMake, build and run Debug and Release CTest suites.
3. **Inspect** desktop smoke with scratch directories and fake backend.
   The test-writer supplies fake provider executables and a scratch
   `LOCALAPPDATA` for the launched test process. Drive the balance window in
   the deterministic demo with scripted account data, or through a desktop
   test harness using `SessionOptions::make_runner`. The real application
   has no test-only key override or alternate balance URL. For offline
   desktop fake DeepSeek use a synthetic service URL outside the official
   origin so the balance probe remains disabled.
   Open a workspace, close Nexus without submitting, relaunch and see
   the folder restored. Open Terminal, run `Get-Location` and confirm
   exact workspace; edit, save and reopen a UTF-8 file. Try Cancel and
   Discard switching with dirty files. Run the delayed fake session and
   check live steering, activity, token values, provider Working and both
   account windows plus balance, clickable bubbles, departure, completed
   desk report, review reappearance and history. Recheck
   `--demo --screenshot` with and without assets and inspect the layout at
   both screen sizes. Confirm the child processes are gone on exit.
4. **Inspect** authorized provider smoke separately from the offline suite.
   On installed Codex verify v2 launch, an actual accepted steer during an
   in-flight lead and read-only sandbox on the resumed thread. Validate no
   subagent tools, final result schema and actual account durations. On
   Claude verify the two captured windows when the account emits them and
   prompt delivery on the first safe lead boundary. With DeepSeek verify a
   balance response without logging credentials. Record provider/version,
   whether account windows were available, and whether values arrived during
   or after the turn. No provider smoke is required of offline tests.

Out of scope: direct user steering of non-lead agents, replanning after the
plan is published, automatic reopening of completed tasks for steering,
provider login or quota reset actions, full terminal-emulator compatibility,
multiple persistent terminals, filesystem edits outside the workspace,
unsaved buffer/terminal restoration across app restarts, language servers
and voice. The design has no user-blocking open questions. Existing profile
decisions on default lead, shell permissions and model stay in force.
