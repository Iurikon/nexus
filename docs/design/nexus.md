# The Nexus: software design

A native Windows command centre. The user writes one prompt; a lead agent splits
it into tasks; agents from several providers carry them out, ask each other
questions, and review each other's work. An isometric office shows who does what.

Profile: `EXECUTOR.md`. Art and sprite rules: `docs/design/art.md`. This document
covers `src/`, the build files and the interfaces that tests use.

A session does one run at a time in one workspace folder. The program holds up to four
sessions side by side, each in its own office: `docs/design/parallel-offices.md`, which is
newer where the two differ. The code editor and the terminal are described in
`docs/design/nexus-live-workspace.md`. Nothing is built for voice input.

## 1. Facts this rests on

Checked on 2026-12-24 with Claude CLI 2.1.357 and Codex CLI 0.180.0-alpha. Items
marked *local* were checked against a local logging server, so they show what the
CLI sends, not what a model does with it.

| Fact | Checked |
|---|---|
| Claude `--tools Read,Glob,Grep` leaves only those tools plus `StructuredOutput`. No agent, skill or scheduling tools remain. It can differ on each resume | local |
| Claude with `--json-schema` puts the answer in `result.structured_output`; `result.result` holds the same JSON as text | real turn |
| Claude `result.subtype` can be `success` while `is_error` is true. Only `is_error` counts | local |
| Claude in `acceptEdits` denies shell commands. Nobody can answer a prompt | real turn |
| A separate `CLAUDE_CONFIG_DIR` has no Claude login | `auth status` |
| With `ANTHROPIC_BASE_URL` and `ANTHROPIC_AUTH_TOKEN` set, the token goes to that URL as a bearer header | local |
| DeepSeek works through the Claude CLI with `deepseek-flash` | real turn |
| Codex accepts options before `resume`. `-s read-only` on resume replaces an earlier `workspace-write` | local |
| Codex refuses `--no-subagents` on resume | real error |
| Codex `--output-schema` accepts the report schema of section 5 and answers with it | real turn |
| Codex wraps tools in an extra `tool_call` item called `exec` | real turn |

**Not checked:** structured output from DeepSeek, `deepseek-v4-pro`, a real resumed
turn with either CLI, and the wording of usage-limit errors. The design tolerates
all four: see text fallback, repair turn and rerouting.

## 2. Shape

```
nexus.exe (src/app)                      raylib, Dear ImGui
   |  Session: the app's way to runs, settings and history; one per office
nexus_core (src/core)                    no raylib, no ImGui
   Session -- SessionHub                 shared by all: Config, account usage, saved runs
      |
   Engine                                one thread, no clock or process of its own
      |  TurnRunner  <-- seam
      +-- CliTurnRunner                  Claude, Codex, Gemini, DeepSeek
      |      +-- run_process             one child process in a job object
      +-- ScriptedRunner                 demo mode and tests
```

| Module | Interface | What it hides | If deleted |
|---|---|---|---|
| `session` | one object per office that the app calls each frame | wiring, history, config, redaction of prompts | the app would do it all |
| `session_hub` | one opaque object that sessions share | one copy of settings, account usage and saved runs; which folders and chats are in use | offices overwrite each other's files |
| `engine` | `start`, `cancel`, `pump` | scheduling, messages, reviews, repair, rerouting, prompts | the product is gone |
| `turn` | `TurnRunner` | how an agent runs. Two real adapters | no demo mode, no engine tests |
| `cli_runner` | `TurnRunner` plus discovery | flags, stream formats, environments, keys, threads | every caller learns two CLIs |
| `process` | one blocking function | jobs, pipes, quoting, UTF-8, timeouts | spread over the runner |
| `plan` | parse and validate | schemas, fallbacks, path rules | the engine trusts model output |
| `events` | `Event`, `RunState`, `apply` | how a run is rebuilt from its events | floor, panels and history each do it |

**One model for everything.** The engine only emits events. `apply` folds them into
a `RunState`. The floor, the panels and saved history all read that.

**Threads.** `Session` and `Engine` belong to the UI thread and take no locks.
`CliTurnRunner` owns its worker threads. `poll()` is the only crossing point.
Process creation happens on a worker, so the UI does not stall.

**Strings** are UTF-8 `std::string`. Convert to `std::filesystem::path` through
`path_from_utf8`, never through the narrow constructor.

## 3. How a run works

1. **Plan.** The lead gets the prompt, the providers, the roles and the rules, with
   read-only access. It returns a plan. With no tasks, its `reply` is the answer and
   the run is done.
2. **Work.** Tasks start in plan order when their dependencies are done, a slot is
   free, and no writer holds an overlapping path.
3. **Messages** travel between agents through the Nexus (below).
4. **Review.** A reviewer's blockers go back to the author, then the reviewer looks
   again, up to `max_reviews`.
5. **Summary.** The lead resumes with all results and writes the final answer.

The Nexus is the only executor. Children cannot start agents: Claude has no tool
for it, Codex has it disabled, and every prompt says so.

### Roles

| Role | Archetype |
|---|---|
| `lead` | `lead` |
| `designer` | `designer` |
| `test-writer` | `tester` |
| `reviewer` | `reviewer` |
| `agent-implementer`, `ai-implementer`, `backend-implementer`, `frontend-implementer`, `web-server-implementer`, `web-ui-implementer`, `general` | `implementer` |
| `blender-designer`, `blender-implementer` | `artist` |

Any other string maps to `implementer` for drawing, and is an error in a plan.

**Role text** comes from the user's own agent files and goes into the first prompt,
so it works the same for every provider. Order: `<home>/.claude/agents/<role>.md`
without its front matter, then `<home>/.codex/agents/<role>.toml` (the text between
`developer_instructions = """` and the next `"""`), then nothing. For roles ending
in `-implementer`, add the body of
`<home>/.claude/skills/executor-implement/SKILL.md` if it exists.

### Turns

A turn is one child process. Later turns of an agent resume its session.

| Purpose | When | Access | Schema |
|---|---|---|---|
| `plan` | start of a run | read | plan |
| `work` | first turn of a task | the task's | report |
| `continue` | all answers arrived | the task's | report |
| `reply` | someone asked this agent | read | report |
| `fix` | a reviewer sent blockers | the task's | report |
| `review` | the fixes are finished | read | report |
| `repair` | the last answer was unusable | read | same as before |
| `summary` | all tasks ended | read | report |

An unusable answer gets **one** repair turn. A second one fails the task (or the
run, for the plan; the summary falls back to a local one).

A report with status `failed` fails the task. The reason is its `summary`, or `The agent
gave no reason` if that is blank.

### Scheduling

- `max_parallel` counts every active turn, whatever its purpose.
- Among turns that are ready, order is: `reply`, `repair`, `continue`, `fix`,
  `review`, then `work`; ties by plan order.
- A write task takes its paths at its first turn and holds them until it is done,
  failed or cancelled, also while it waits for an answer. A `fix` turn takes them
  again. Replies are read-only and need no paths, so waiting cannot deadlock.
- Two path lists overlap if any entry of one equals or contains an entry of the
  other, by whole path components, ignoring case. An empty list means the whole
  workspace, so such a writer runs alone among writers. Readers never block.
- Paths are a promise by the agent, not a fence. After each write turn, every
  reported file outside the task's paths gives a warning notice that names it. A
  reported name that `normalize_path` refuses counts as outside.
- Paths are compared as text, never looked up on disk. Known limit: two names that only
  the disk can link (junctions, symbolic links, 8.3 short names such as `PROGRA~1`)
  count as separate, so two writers could then work on the same file.
- When a dependency fails or is skipped or cancelled, the task is `skipped` with
  `Dependency <id> did not finish`.

### Messages

Agents put messages in their report. The Nexus routes them.

| Kind | Recipient has not started | Is running or waiting | Is done | Failed, skipped, cancelled |
|---|---|---|---|---|
| `info` | in its first prompt | with its next turn | dropped | dropped |
| `question` | goes to `lead` | after its current turn, `reply` | `reply` now | goes to `lead` |
| `answer` | dropped | with its next turn | dropped | dropped |

- A question that goes to `lead` instead has `to` = `lead` from its `message_sent` on.
  The prompt of the lead's reply names the agent it was meant for.
- `info` to `lead` is delivered with the summary.
- An `info` or `answer` that finds no next turn before its recipient ends is dropped
  at that point. Dropped messages stay visible, with the reason
  `Recipient has finished`, `Recipient has not started`, `Unknown recipient` or
  `Question limit reached`.
- A question needs status `waiting`. In a report with another status, and in a
  `reply` turn, a question becomes `info`. So a question costs at most one reply and
  one continue, and chains cannot grow.
- Status `waiting` without a question is an unusable answer.
- The answer to a question is the first message in the reply turn addressed to the
  asker, else the reply's `report`, else its `summary`. It is sent as kind `answer`.
  The status of a reply turn changes nothing for the agent that replied.
- If a reply turn fails, or the recipient is unknown, the asker is told: `No answer:
  <reason>. Decide yourself and state the assumption.`
- An agent asked by several others gets all their questions in one reply turn, and
  every asker gets an answer.
- The asker continues when all its questions are settled.
- `No answer: ...` and the text for the question limit are only in the prompt. They
  are not events.
- After `max_questions` waiting reports, the questions of the next one are sent and
  dropped at once with `Question limit reached`. The agent
  continues with `Question limit reached. Decide yourself and state the
  assumption.` If it waits again, the task fails with `Question limit reached`.

### Reviews

- A task with `reviews` has role `reviewer` and depends on those tasks.
- Blockers decide, whatever the verdict says. Without a blocker, `approved` and
  `changes_requested` both mean the review is done. Verdict `none` without a blocker is
  an unusable answer, with the error `a review needs a verdict`. This holds for tasks
  with `reviews` whose status is `done`; `waiting` and `failed` are handled first.
- With blockers: one message of kind `findings` goes to each author, holding the
  blockers for its task. A finding for a task it does not review goes to the first
  task in `reviews`. Each author gets a `fix` turn and is `running` again; the
  reviewer is `waiting`. When all fixes are done, the reviewer gets a `review` turn
  with their reports.
- Two reviewers of the same author: each gets its own `fix` turn, one after another, in
  the order the blockers came in. A `review` turn waits until no author of that
  reviewer has a fix running or queued, so nobody reviews files that are changing. If a
  fix fails, the author's queued fixes are dropped and every reviewer waiting for one of
  them fails too.
- After `max_reviews` reviews with blockers left, the reviewer's task fails with
  `Blockers remain after <n> reviews`. If a fix fails, it fails with
  `Fix of <id> failed`.

### Providers during a run

- Before the plan is shown, a task whose provider is empty or unavailable moves to
  the available provider with the fewest tasks in this plan; ties by config order.
  Moving away from a named provider gives exactly one notice, with the moving agent in
  `agent`, whenever it happens: at the start, before the plan, or during the run.
- If a first turn (`plan` or `work`) ends as `unavailable` or `limited`, that
  provider is out for the rest of the run and the turn starts afresh with the next
  one by the same rule. A write task is then told: `Another agent was cut off during
  this task. Check the workspace for partial work first.` With none left it fails.
- Tasks that have not started and were meant for a provider that is out move too.
- The same result on a later turn fails the task: its session cannot move. A later turn
  is still tried on its own provider when that provider is out, because the limit may
  have ended.
- **The lead moves at any time**, because it holds no files. If its provider is out, or
  its `reply` or `summary` turn ends as `unavailable` or `limited`, the same turn runs
  with another available provider in a new session: the one with the fewest tasks, ties
  by config order, like any other move, and with a notice. A
  new session is told the user's prompt and, for every task, id, title, role, status and
  summary so far, on top of what the turn needs anyway. Later turns, and a continued
  conversation, use that new session. With no provider left, or if a `repair` turn of the
  lead ends this way, the turn has failed: the asker gets `No answer: ...`, the summary
  is the local one, the plan fails the run.

### End states

- `done`: every task is done. `failed`: any task failed or was skipped, or planning
  failed. A summary is still written when there was a plan.
- **Cancel**: all agents that have not ended become `cancelled` at once. The run ends
  as `cancelled` when every child has gone. No summary.
- If the summary turn fails, the summary is one line per task:
  `<id> <title>: <status>. <summary or reason>`.

## 4. Core interfaces

Headers live in `src/core/nexus/` and are included as `<nexus/...>`. Copy them as
written; additions are private to the `.cpp` files. All are in namespace `nexus`.

### `nexus/plan.h`

```cpp
#pragma once
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus {

enum class Access { read, write };
enum class MessageKind { info, question, answer, findings };   // agents may use the first three
enum class ReportStatus { done, waiting, failed };
enum class Verdict { none, approved, changes_requested };

struct PlanTask {
  std::string id, title, role, provider, instructions;
  std::vector<std::string> depends_on, paths, reviews;
  Access access = Access::read;
};
struct Plan {
  std::string reply;
  std::vector<PlanTask> tasks;
};
struct PlanRules {
  std::vector<std::string> providers;      // known ids, available or not
  int max_tasks = 8;
};

struct OutMessage { std::string to; MessageKind kind = MessageKind::info; std::string body; };
struct Finding { std::string task; bool blocker = false; std::string body; };
struct Report {
  ReportStatus status = ReportStatus::done;
  std::string summary, report;
  std::vector<std::string> files_changed;
  std::vector<OutMessage> messages;
  Verdict verdict = Verdict::none;
  std::vector<Finding> findings;
};

const std::string& plan_schema();          // JSON Schema text of section 5
const std::string& report_schema();

// On failure: nullopt, and at least one line in errors.
std::optional<Plan> parse_plan(std::string_view text, const PlanRules&,
                               std::vector<std::string>& errors);
std::optional<Report> parse_report(std::string_view text, std::vector<std::string>& errors);

const std::vector<std::string>& plan_roles();                     // every role but "lead"
std::optional<std::string> normalize_path(std::string_view);      // nullopt: not allowed
bool paths_overlap(const std::vector<std::string>&, const std::vector<std::string>&);
}
```

Finding the JSON: the whole trimmed text; else the last fenced `json` block; else
from the first `{` to the last `}`. A line that starts with the fence may say more after
`json` and a space, such as `title=x`, but no backtick. A fence inside a line opens a
block only if `json` ends the line. A block on one line is left to the last step.

`normalize_path`: `\` becomes `/`; `.` parts, repeated `/` and a trailing `/` go; `.`
and the empty text give `""`, the workspace. A leading `/` or `//` is absolute. A `paths` entry `""` makes the whole list empty.
Not allowed, because Windows gives one file several such names, or none:

- absolute paths, and any of `* ? < > | " :`; the colon covers drive letters and
  streams such as `a.txt::$DATA`
- control characters: below 0x20, and 0x7F
- a part that starts with a space, or ends in a space or a dot. So `..`, `...` and
  `.. ` are refused; only the part `.` is dropped

Device names (`NUL`, `src/con.txt`) stay allowed: they never make two tasks share a file,
and newer versions of Windows allow most of them as file names.

Leniency, for models without strict schemas: only `id`, `title`, `role` and
`instructions` are required in a task, and only `status` in a report. The rest
default to the C++ defaults. A wrong type is an error.

Plan corrections, silently: reviewed tasks are added to `depends_on`; a task with
`reviews` gets `read` access; duplicate entries in a list go.

Plan errors, exactly:

```
not valid JSON
missing field: tasks
missing field: tasks[0].title
wrong type: tasks[0].paths
too many tasks: 9, at most 8
task <id>: invalid id
task <id>: duplicate id
task <id>: unknown role "<role>"
task <id>: unknown provider "<provider>"
task <id>: empty instructions
task <id>: unknown dependency "<id>"
task <id>: unknown review target "<id>"
task <id>: only a reviewer can review
task <id>: invalid path "<path>"
dependency cycle: a -> b -> a
```

An id matches `[a-z0-9][a-z0-9_-]{0,31}` and is not `lead`. An empty provider is
fine. A task that depends on or reviews itself is a cycle. The cycle starts at its
first task in plan order.

Order of plan errors:

1. All `missing field` and `wrong type` lines, in plan order, and within a task in the
   order `id`, `title`, `role`, `provider`, `depends_on`, `access`, `paths`, `reviews`,
   `instructions`. If there are any, stop here.
2. `too many tasks`.
3. The `task <id>:` lines, by task in plan order, within a task in the order of the
   table. A duplicate id is reported at its later task.
4. The cycle, only if there is no other error.

At most 20 lines, for plans and reports; more end with the line `and <n> more`, where n
counts the lines left out. Control characters in an error line are shown as `?`.

JSON that is not an object gives `not valid JSON`, for plans and reports. In a plan,
`reply` or `tasks` may be missing, but a plan with neither a task nor a `reply` that
says something is unusable: `missing field: tasks`. An unknown enum value gives
`wrong type: <field>`, such as `wrong type: tasks[0].access`; only `role` and
`provider` have their own lines. A list with an entry of the wrong type gives the line
of the list, `wrong type: tasks[0].paths`; a task that is not an object gives `wrong
type: tasks[0]`. Instructions of only white space are empty.

Reports: `to` and `body` of a message and `body` of a finding are required, as in
`missing field: messages[0].to` and `missing field: findings[0].body`. A missing `kind`
is `info`. A missing `task` is empty, so the finding goes to the first task in
`reviews`. A missing `severity` is `blocker` if the verdict is `changes_requested`, else
`note`: a review must not pass because a model left a key out. Kind `findings` is a
wrong type here. All errors are listed in the order `status`, `summary`, `report`,
`files_changed`, `messages`, `verdict`, `findings`. Only without any of these does
`waiting` without a question give `waiting needs a question`. The schemas of section 5
stay as they are, with everything required; this is for models that ignore them.

### `nexus/events.h`

```cpp
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <nexus/plan.h>

namespace nexus {

enum class TaskStatus { pending, running, waiting, done, failed, cancelled, skipped };
enum class RunStatus { idle, planning, running, summarizing, done, failed, cancelled };
enum class TurnPurpose { plan, work, continue_, reply, fix, review, repair, summary };
enum class Archetype { designer, tester, implementer, reviewer, artist, lead };

Archetype archetype_for(std::string_view role);
std::string_view to_string(TaskStatus);
std::string_view to_string(RunStatus);
std::string_view to_string(TurnPurpose);   // continue_ gives "continue"
std::string_view to_string(Archetype);
std::string_view to_string(MessageKind);

struct Usage {
  std::int64_t input_tokens = 0;           // cached tokens included
  std::int64_t output_tokens = 0;
  double cost_usd = 0;                     // 0 when unknown
};

struct Message {
  std::string id;                          // "m1", "m2", ... within the run
  std::string from, to;                    // "lead" or a task id
  MessageKind kind = MessageKind::info;
  std::string body;
};

enum class EventKind {
  run_started, run_status, plan_ready, task_status, turn_started, turn_finished,
  session, text, tool_started, tool_finished, message_sent, message_delivered,
  message_dropped, usage, notice, run_finished
};

struct Event {
  std::int64_t seq = 0;                    // 1, 2, 3 ... within the run
  std::int64_t time_ms = 0;                // Unix time
  EventKind kind = EventKind::notice;
  std::string agent, provider, text, ref;
  bool error = false;
  std::optional<TaskStatus> status;
  std::optional<RunStatus> run_status;
  std::optional<Usage> usage;
  std::optional<Message> message;
  std::optional<Plan> plan;
};

std::string to_line(const Event&);                       // one JSON object, no newline
std::optional<Event> event_from_line(std::string_view);  // nullopt if not an event
// A known key with a value of the wrong type is not an event. Broken UTF-8 becomes U+FFFD.

enum class EntryKind { text, tool, message_in, message_out, notice, error };
struct TranscriptEntry {
  std::int64_t time_ms = 0;
  EntryKind kind = EntryKind::text;
  std::string text;
  std::string ref;                         // tool call id or message id
  std::string detail;                      // result of a tool
  bool finished = true;                    // false while a tool runs
  bool error = false;
};

struct AgentState {
  std::string id, title, role, provider, session;
  TaskStatus status = TaskStatus::pending;
  std::int64_t status_since_ms = 0;
  std::int64_t last_talk_ms = 0;           // 0: never
  bool turn_active = false;
  int turns = 0;
  std::string activity;                    // what it is doing now, "" if nothing
  std::string summary;                     // text of its last task_status
  Usage usage;
  std::vector<TranscriptEntry> transcript;
};

struct MessageState {
  Message message;
  std::int64_t sent_ms = 0;
  enum class State { sent, delivered, dropped } state = State::sent;
  std::string reason;                      // why it was dropped
};

struct RunState {
  RunStatus status = RunStatus::idle;
  std::int64_t started_ms = 0, finished_ms = 0;
  std::string prompt, workspace, summary;
  Plan plan;
  std::vector<AgentState> agents;          // lead first, then plan order
  std::vector<MessageState> messages;
  std::vector<std::string> notices;        // notices that belong to no agent
  Usage usage;                             // sum over agents

  const AgentState* agent(std::string_view id) const;   // nullptr if unknown
};

void apply(RunState&, const Event&);       // run_started resets the state first
}
```

**Event fields.** Only these are set, apart from `seq`, `time_ms` and `kind`.

| Kind | Fields | Effect in `apply` |
|---|---|---|
| `run_started` | `text` prompt, `ref` workspace, `provider` of the lead | state reset; agent `lead` added, title `Lead`, role `lead` |
| `run_status` | `run_status` | |
| `plan_ready` | `plan`, providers already final | one `pending` agent per task |
| `task_status` | `agent`, `status`, `provider`, `text` summary or reason | also sent for `lead`; an empty `provider` changes nothing |
| `turn_started` | `agent`, `provider`, `ref` purpose | `turn_active`, `turns + 1`, `activity` is the purpose; `provider` unless empty |
| `turn_finished` | `agent`, `error`, `text` reason if error | `turn_active` false, `activity` empty; error adds an `error` entry |
| `session` | `agent`, `ref` | |
| `text` | `agent`, `text` | entry; `activity` is its first line |
| `tool_started` | `agent`, `ref`, `text` label | unfinished `tool` entry; `activity` is the label |
| `tool_finished` | `agent`, `ref`, `text` result, `error` | completes the entry with that `ref`; `text` goes to `detail`; `activity` stays until something replaces it |
| `message_sent` | `message` | `message_out` entry and `last_talk_ms` for the sender |
| `message_delivered` | `ref` message id | `message_in` entry and `last_talk_ms` for the recipient |
| `message_dropped` | `ref`, `text` reason | |
| `usage` | `agent`, `usage` of this turn | added to agent and run |
| `notice` | `agent` or empty, `text` | entry of the agent, or `notices` |
| `run_finished` | `run_status`, `text` summary | `finished_ms` |

The lead is `running` during its turns, `waiting` while tasks run, and ends like the
run. `status_since_ms` changes only when the status does. `turn_finished` also marks
tools that are still open as finished, without changing their `error`.

**Cuts.** The engine cuts before it emits: tool results to 2,000 bytes, every other
`text` and message body in an event to 65,536 bytes. The result, including the `...` at
its end, is never longer than the limit and never splits a UTF-8 character. Text at
the limit is left alone. Tool labels and
reports inside prompts follow the same rule with their own limits.
Prompts to agents use the uncut text, apart from the 8,000 bytes for reports.

**JSON line.** Keys as the C++ fields: `seq`, `time_ms`, `kind`, `agent`, `provider`,
`text`, `ref`, `error`, `status`, `run_status`, `usage`, `message`, `plan`. Enum
values are the names above. The first three are always there; the others only when
they are not empty or false. Unknown keys are ignored.

### `nexus/turn.h`

```cpp
#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include <nexus/events.h>

namespace nexus {

struct TurnRequest {
  std::string agent;                       // "lead" or task id
  TurnPurpose purpose = TurnPurpose::work;
  std::string provider;
  std::string prompt;
  std::string schema;
  std::string session;                     // empty: new session
  Access access = Access::read;
  std::filesystem::path workspace;
};

enum class TurnOutcome { ok, failed, cancelled, timed_out, unavailable, limited };
enum class TurnEventKind { session, text, tool_started, tool_finished, usage, notice, finished };

struct TurnEvent {
  std::uint64_t turn = 0;
  TurnEventKind kind = TurnEventKind::text;
  std::string text;                        // finished: the reason, unless ok
  std::string ref;                         // session id or tool call id
  bool error = false;
  Usage usage;
  TurnOutcome outcome = TurnOutcome::ok;   // finished only
  std::string result;                      // finished and ok: the final answer
};

// Used from one thread. start and cancel return at once and do not throw.
// After start(id), poll gives that turn's events in order, and exactly one
// `finished`, which is the last. cancel of an unknown or ended turn does nothing.
class TurnRunner {
 public:
  virtual ~TurnRunner() = default;
  virtual void start(std::uint64_t id, const TurnRequest&) = 0;
  virtual void cancel(std::uint64_t id) = 0;
  virtual std::vector<TurnEvent> poll() = 0;
};

struct ScriptStep { int delay_ms = 0; TurnEvent event; };   // delay after the previous step

// Plays the steps the script returns for each request. Sets `turn` itself.
// A script without `finished` never ends until cancelled. After cancel, the rest is
// skipped and the next poll gives `finished` with outcome cancelled.
class ScriptedRunner final : public TurnRunner {
 public:
  using Script = std::function<std::vector<ScriptStep>(const TurnRequest&)>;
  ScriptedRunner(Script, std::function<std::int64_t()> now_ms);
  ~ScriptedRunner() override;
  void start(std::uint64_t id, const TurnRequest&) override;
  void cancel(std::uint64_t id) override;
  std::vector<TurnEvent> poll() override;
 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
}
```

`ScriptedRunner`: a cancel also drops steps that were due but not yet polled. Steps
after `finished` are ignored.

### `nexus/config.h`

```cpp
#pragma once
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus {

std::filesystem::path path_from_utf8(std::string_view);
std::string path_to_utf8(const std::filesystem::path&);

enum class EnvScope { user, machine };

// Everything read from the machine. Tests build their own; only system() touches
// the real one.
struct HostEnv {
  std::map<std::string, std::string> vars;     // process environment
  std::function<std::optional<std::string>(EnvScope, std::string_view name)> registry;
  std::filesystem::path home, local_app_data;
  static HostEnv system();
};

enum class CliKind { claude, codex };

struct ProviderConfig {
  std::string id, label;
  CliKind kind = CliKind::claude;
  bool enabled = true;
  std::string exe;                         // empty: find it
  std::string model, effort;               // empty: the CLI's own default
  std::string api_key_env;                 // name of a variable, never a key
  std::string base_url;                    // set: a Claude-compatible service
};

struct Limits {
  int max_parallel = 4;                    // 1 to 8
  int max_tasks = 8;                       // 1 to 16
  int max_reviews = 3;                     // 1 to 5
  int max_questions = 3;                   // 0 to 5
  int idle_minutes = 15;                   // 1 to 120
  int turn_minutes = 60;                   // 1 to 480
};

struct Config {
  std::string lead = "claude";
  std::string last_workspace;
  bool allow_shell = false;                // Claude-kind writers may run commands
  Limits limits;
  std::vector<ProviderConfig> providers;
  static Config defaults();
};

struct ProviderStatus {
  std::string id, label;
  bool available = false;
  std::string reason;                      // empty when available
  std::filesystem::path exe;
  std::string key_source;                  // "", "process", "user" or "machine"
};

std::filesystem::path data_dir(const HostEnv&);              // <local_app_data>/Nexus
Config load_config(const HostEnv&, std::string& error);      // defaults if absent
// keep_old: config.json.bad gets the old file even if it is usable.
bool save_config(const HostEnv&, const Config&, std::string& error, bool keep_old = false);
}
```

`path_to_utf8` keeps the separators as they are.

Default providers, in order:

| id | label | kind | model | api_key_env | base_url |
|---|---|---|---|---|---|
| `claude` | Claude | claude | | | |
| `codex` | Codex | codex | | | |
| `gemini` | Gemini | antigravity | `gemini-helium`, effort `medium` | | |
| `deepseek` | DeepSeek | claude | `deepseek-flash` | `DEEPSEEK_API_KEY` | `https://api.deepseek.com/anthropic` |

`<data_dir>/config.json`, UTF-8: `{"schema":1,"lead","last_workspace","allow_shell",
"limits":{...},"providers":[{...}]}`, keys as the fields, `kind` `"claude"`,
`"codex"` or `"antigravity"`. Missing keys take defaults; numbers out of range are clamped
(any JSON number: a fraction is cut off, `1e10` is too big); an entry
without `id`, or with an `id` seen before, is ignored. In a provider entry, missing
keys take the values of the table above if the `id` is in it, else those of the
struct. Without a `providers` key all three defaults apply; a list that is there is
used as it is. A value of the wrong type counts as missing, with one exception: an
`enabled` that is not true or false means false, so that a provider somebody tried to
switch off stays off. List entries that are not objects are ignored. A file that cannot be used gives the defaults and an
error, and the first save keeps a copy as `config.json.bad`. The error is `Settings could
not be read: not valid JSON`, also when the top level is not an object, or `Settings
could not be read: unsupported schema` when `schema` is there and is not 1. A file that is there but cannot
be opened (locked, or a folder) gives the defaults and `Settings could not be read: the
file cannot be opened`. Loading makes no `.bad`, and saving fails if it cannot be
replaced. After that error `submit` does not save `last_workspace`, or defaults would
replace good settings once the lock is gone; only `Session::save_config` saves. It then passes
`keep_old`, so the settings that were never shown stay as `config.json.bad`; if that copy
cannot be made, saving fails. Never add
the parser's own message: it quotes the file, which may hold a pasted key. Saving
clamps numbers like loading does, and `Session::config()` then has the clamped values.

Saving, in this order, so that `config.json` is never missing or half written: copy the
old file to `config.json.bad` if it is unusable or `keep_old` is set (an older `.bad` is
replaced); write `config.json.<process id>.tmp` and flush it to disk; replace
`config.json` with it. If a step fails, `config.json` is as before and no `.tmp` stays.

`api_key_env` is empty or matches `[A-Za-z_][A-Za-z0-9_]*`. Otherwise saving fails
with `<label>: enter the name of an environment variable, not a key`, and loading
blanks the field with the same text as error. With several bad fields, loading blanks
them all; the first in list order is reported. The value is never repeated.

### `nexus/process.h`

```cpp
#pragma once
#include <chrono>
#include <filesystem>
#include <functional>
#include <map>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace nexus {

struct ProcessSpec {
  std::filesystem::path exe;
  std::vector<std::string> args;           // without the program name
  std::filesystem::path cwd;
  std::map<std::string, std::string> env;  // the complete environment
  std::string stdin_text;                  // written, then the pipe is closed
  std::chrono::milliseconds idle_timeout{0};    // no output for this long; 0: none
  std::chrono::milliseconds total_timeout{0};   // 0: none
};

struct ProcessExit {
  enum class Reason { exited, start_failed, cancelled, idle_timeout, total_timeout };
  Reason reason = Reason::exited;
  int code = 0;
  std::string error;                       // start_failed: why
  std::string stderr_tail;                 // last 8 KiB
};

// Runs a child and returns when it and all its descendants are gone. on_line gets
// each stdout line on the calling thread, without its line ending.
ProcessExit run_process(const ProcessSpec&, std::stop_token,
                        const std::function<void(std::string_view line)>& on_line);

std::wstring quote_arguments(const std::filesystem::path& exe,
                             const std::vector<std::string>& args);
}
```

- `CreateProcessW` with `CREATE_NO_WINDOW`, a Unicode environment block sorted
  without case, and an attribute list with exactly the three pipe handles. Parallel
  starts must not inherit each other's pipes, or stdin never closes.
- The child starts inside its own job object with `KILL_ON_JOB_CLOSE` (attribute
  `PROC_THREAD_ATTRIBUTE_JOB_LIST`), so there is no moment outside it. Children die
  with the Nexus, even after a crash. No breakaway.
- stdin, stdout and stderr are served at the same time, so no size of prompt or
  output can deadlock. A child that closes stdin early is not an error.
- When the main process exits, read what is left for at most 2 s, then end the job. A
  background process that keeps the pipe open cannot hang a turn.
- Output on stdout or stderr resets the idle time.
- `\r\n` and `\n` end a line. A last line without an ending counts. Empty lines are
  skipped. A line over 16 MiB is dropped whole. Broken UTF-8 becomes U+FFFD.
- `quote_arguments` follows the rules of `CommandLineToArgvW`. Over 32,767 characters:
  start fails with `Command line too long`.
- **One start at a time.** Overlapping `CreateProcessW` calls stalled for about 5,000 ms
  in 10 of 12 runs of 8 parallel starts on this machine, and in 1 of 12 with a mutex.
  The cause is unknown. So a mutex in the program covers that call and nothing else. It
  is never taken on the UI thread. A stop request ends the wait for it: `cancelled`, and
  nothing starts. A stop during the call ends the child as soon as it exists. Both time
  limits count from the moment the child exists, not from the wait.

### `nexus/cli_runner.h`

```cpp
#pragma once
#include <map>
#include <memory>
#include <optional>
#include <nexus/config.h>
#include <nexus/process.h>
#include <nexus/turn.h>

namespace nexus {

struct Secret { std::string value; std::string source; };    // "process", "user", "machine"
std::optional<Secret> find_secret(const HostEnv&, std::string_view name);
std::string redact(std::string text, const std::vector<std::string>& secrets);

std::vector<ProviderStatus> discover_providers(const Config&, const HostEnv&);
std::map<std::string, std::string> child_environment(const Config&, std::string_view provider,
                                                     const HostEnv&);
std::vector<std::string> cli_arguments(const Config&, const TurnRequest&,
                                       const std::filesystem::path& schema_file);

// Turns stdout lines into events. `turn` is left 0.
class StreamParser {
 public:
  explicit StreamParser(CliKind);
  ~StreamParser();
  std::vector<TurnEvent> feed(std::string_view line);   // unknown or broken: nothing
  TurnEvent finish(const ProcessExit&);                 // call once, last
 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

class CliTurnRunner final : public TurnRunner {
 public:
  CliTurnRunner(Config, HostEnv);
  ~CliTurnRunner() override;               // ends all children, then returns
  void start(std::uint64_t id, const TurnRequest&) override;
  void cancel(std::uint64_t id) override;
  std::vector<TurnEvent> poll() override;
 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
}
```

**Finding the CLI**, first hit wins:

1. `exe` from the settings. A path with another extension is refused with
   `Only .exe files can be started`. If a configured `.exe` is missing, stop:
   `Executable not found: <path>`.
2. `claude.exe` or `codex.exe` in `PATH`, a name compared without case, since Windows
   often has `Path`. Only `.exe`; scripts are ignored.
3. Folders in `<home>/.vscode/extensions` named `<prefix><version>-win32-x64`, with
   prefix `anthropic.claude-code-` or `openai.chatgpt-`, newest version by numeric
   comparison of its parts, in which the file exists:
   `resources/native-binary/claude.exe` or `bin/windows-x86_64/codex.exe`. Names
   starting with a dot never match.
4. Codex: `<local_app_data>/OpenAI/Codex/bin/*/codex.exe`, newest file.

**Whose login.** Only the provider with id `claude`, without `base_url` and without
`api_key_env`, may use the user's Claude login. Any other provider of kind claude
needs both `base_url` and `api_key_env`. A provider of kind codex may have neither.
What breaks this is unavailable, `CliTurnRunner::start` checks it again and ends the
turn as `unavailable` with the same reason, and no process starts. The same goes for a
key or a program that has gone missing since. The three reasons:

- `No service address: set base_url in config.json`
- `No key variable: set api_key_env in the settings`
- `Codex providers cannot use base_url or api_key_env`

The checks report the first applicable reason in this order.

1. `Disabled in settings`
2. The three login and service settings reasons above
3. `Invalid Claude provider id`
4. `Only .exe files can be started`
5. `Executable not found: <path>`
6. `Claude CLI not found` or `Codex CLI not found`
7. `No API key: set <api_key_env>`

Available means the CLI and key exist. A missing login shows at the first turn.

**Keys.** `find_secret` looks at the process environment, then the User, then the
Machine variables in the registry (`HKCU\Environment`,
`HKLM\SYSTEM\CurrentControlSet\Control\Session Manager\Environment`), read-only, on
every start, because a program does not see variables set after its parent started.
An empty value counts as absent. A key exists only in memory and in the environment
block of its own provider's child. Names of process variables are compared without
case; an empty `registry` function finds nothing. Every stdout and stderr line of every child has
all configured keys replaced by `[redacted]` before parsing. `redact` ignores
secrets shorter than 8 characters. Never put a key in an error text.

**Child environment**, names compared without case. Start from `vars` and remove:

- every `api_key_env` of every provider;
- every name starting with `ANTHROPIC_`, `CLAUDE_` or `CODEX_`, plus `CLAUDECODE` and
  `OPENAI_API_KEY`.

Then keep or add:

| Provider | Variables |
|---|---|
| all of kind claude | `CLAUDE_CODE_GIT_BASH_PATH` if it was set |
| id `claude`, no `base_url`, no `api_key_env` | `CLAUDE_CONFIG_DIR`, `CLAUDE_CODE_OAUTH_TOKEN` if they were set |
| every other of kind claude | `ANTHROPIC_BASE_URL` and `ANTHROPIC_AUTH_TOKEN` with the key, if there are any; `ANTHROPIC_MODEL`, `ANTHROPIC_DEFAULT_OPUS_MODEL`, `ANTHROPIC_DEFAULT_SONNET_MODEL`, `ANTHROPIC_DEFAULT_HAIKU_MODEL`, `CLAUDE_CODE_SUBAGENT_MODEL`, all set to the model unless it is empty; `CLAUDE_CONFIG_DIR` = `<data_dir>/providers/<id>` |
| codex | `CODEX_HOME` if it was set |

The separate config folder means a DeepSeek child cannot see the Claude login. It is
set even when the address or key is missing, as a second guard. To build this path,
the provider ID must be nonempty and contain only ASCII letters, digits, hyphens,
underscores and dots, with no trailing dot. Windows device stems (CON, PRN, AUX,
NUL, COM0–COM9 and LPT0–LPT9) are refused regardless of case or extension. Custom
IDs that differ only by case resolve to the same directory on case-insensitive
Windows filesystems. The Nexus drops any inherited `ANTHROPIC_API_KEY` so the
Claude provider uses the user's login.

**Arguments**, in this order; brackets are conditions.

Claude, prompt on stdin:

```
-p --output-format stream-json --verbose --strict-mcp-config --permission-prompts none
--permission-mode dontAsk     --tools Read,Glob,Grep                    [read]
--permission-mode acceptEdits --tools Read,Glob,Grep,Edit,Write         [write]
--permission-mode acceptEdits --tools Read,Glob,Grep,Edit,Write,Bash --allowedTools Bash
                                                                        [write, allow_shell]
--json-schema <schema text>
[--model <model>] [--effort <effort>] [--resume <session>]
```

Codex, prompt on stdin:

```
exec --json --skip-git-repo-check -s <read-only|workspace-write> -C <workspace>
--disable multi_agent_v2 --disable apps [--no-subagents: only without a session]
[-m <model>] [--effort <effort>] --output-schema <schema_file>
[resume <session>] -
```

No flag containing `dangerously`, `bypass` or `danger-full-access`, ever. The schema
file is `<data_dir>/tmp/<process id>-<turn id>-<serial>.json`, deleted after the turn. The
serial is counted per process, because every session counts its turns from 1. The child's working folder is the workspace.

**Claude lines**

| Line | Events |
|---|---|
| `system`, subtype `init` | `session` |
| `assistant`, each `text` block that is not empty | `text` |
| `assistant`, each `tool_use` block except `StructuredOutput` | `tool_started`; `ref` is the block id |
| `user`, each `tool_result` for a tool shown before | `tool_finished`; `text` is its text content; `error` if `is_error` is true |
| `rate_limit_event` with `rate_limit_info.status` `rejected` | remembered |
| `result` | `usage`; remembered for `finish` |
| `parent_tool_use_id` not null, or anything else | none |

Input tokens are `input_tokens + cache_creation_input_tokens +
cache_read_input_tokens`. Cost is `total_cost_usd`; `CliTurnRunner` sets it to 0 for
a provider with `base_url`, because the CLI prices it as a Claude model.

`finish`: `is_error` false gives `ok` with `structured_output` as JSON text, or
`result` if there is none. Otherwise the reason is `result`, or the first of
`errors`; `api_error_status` 429 or a remembered rejection gives `limited`, 401 or
403 gives `unavailable`, else `failed`.

**Codex lines**

| Line | Events |
|---|---|
| `thread.started` | `session` from `thread_id` |
| `item.started` or `item.completed`: `command_execution`, `file_change`, `mcp_tool_call`, `web_search` | `tool_started` once per item id; on completion `tool_finished`, `error` if `status` is `failed` or `exit_code` is a number other than 0; `text` is `aggregated_output` if there is any |
| `item.completed`: `agent_message`, phase `commentary` | `text` |
| `item.completed`: `agent_message`, other or no phase | held as the answer; one held before becomes `text` |
| `error` | `notice`: the inner message (see `finish`) if there is one, else the raw text |
| `turn.failed` | remembered |
| `turn.completed` | `usage`: `input_tokens`, `output_tokens`; the turn is complete |
| anything else, `tool_call` included | none |

`finish`: complete with a held answer gives `ok`. Otherwise the reason is the message
of `turn.failed`, or the last `error`. If a message is itself JSON with
`error.message`, that inner text is the reason. Without regard to case, `usage
limit`, `rate limit` or `429` gives `limited`; `401`, `not logged in` or
`unauthorized` gives `unavailable`; else `failed`.

**Both.** The process result decides first: cancelled, timed out, or start
failed, which is `unavailable`. For a timeout, `finish` gives `timed_out` with
`No output` or `Stopped`; `CliTurnRunner`, which knows the limits, makes that
`No output for <n> minutes` or `Stopped after <n> minutes`. If a stream ends without a result: `failed`, `Exited with code <n>`,
then `: ` and the last line of stderr if there is one. Text on stderr alone is never
a failure, and an answer that arrived counts even if the exit code is not 0.

**Tool labels.** Claude: `<name> <argument>`, the first present of `file_path`,
`path`, `pattern`, `command`. Codex: `Shell <command>`, `Edit <first path>` with
` +<n> more`, `Search <query>`, `Tool <tool>`. First line only, at most 160 bytes with the `...`, cut
like other text.

### `nexus/engine.h`

```cpp
#pragma once
#include <memory>
#include <nexus/config.h>
#include <nexus/turn.h>

namespace nexus {

struct RunRequest {
  std::string prompt;
  std::filesystem::path workspace;
  std::string lead_provider;
  std::string lead_session;                // empty: a new conversation
};

struct EngineDeps {
  TurnRunner* runner = nullptr;            // outlives the engine
  std::function<std::int64_t()> now_ms;
  std::function<std::string(std::string_view role)> role_text;   // may be empty
};

// One run at a time, used from one thread. Never blocks.
class Engine {
 public:
  explicit Engine(EngineDeps);
  ~Engine();                               // cancels; does not wait
  bool start(const RunRequest&, const std::vector<ProviderStatus>&, const Limits&,
             std::string& error);
  void cancel();
  std::vector<Event> pump();               // call often; new events, oldest first
  bool active() const;                     // false once run_finished was returned
 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
}
```

`start` errors: `A run is already active`, `The prompt is empty`,
`No provider is available`. An unavailable lead provider is replaced by the first
available one, with a notice. `lead_session` is then ignored.

### `nexus/session.h`

```cpp
#pragma once
#include <filesystem>
#include <memory>
#include <nexus/turn.h>
#include <nexus/config.h>
#include <nexus/events.h>
#include <nexus/session_hub.h>

namespace nexus {

struct SessionOptions {
  bool demo = false;
  HostEnv host;                            // unused in demo mode
  std::function<std::int64_t()> now_ms;    // empty: system clock
  std::function<std::unique_ptr<TurnRunner>(const Config&, const HostEnv&)> make_runner;
  std::string workspace;                   // folder to start with; empty: the last one
  std::shared_ptr<SessionHub> hub;         // empty: one of its own
};

struct SubmitRequest {
  std::string prompt;
  std::string workspace;                   // UTF-8 path of an existing folder
  std::string lead;                        // provider id; empty: from the config
  bool continue_conversation = false;
  bool fresh_session = false;
};

struct RunInfo {
  std::string id, prompt, workspace;       // prompt: first line
  std::int64_t started_ms = 0;
  RunStatus status = RunStatus::idle;
  std::string latest_prompt;
  int runs = 1;
  bool open_elsewhere = false;             // another session with this hub shows this chat
};

enum class ContinueMode { none, resume, replay };
struct Continuation {
  ContinueMode mode = ContinueMode::none;
  std::string title, workspace, provider, reason;
};

// The app's way to runs, settings and history. One thread.
class Session {
 public:
  explicit Session(SessionOptions);
  ~Session();                              // no child of its turns is alive when it returns
  void update();                           // once per frame
  const RunState& run() const;             // the live run or the opened one
  bool busy() const;
  bool submit(const SubmitRequest&, std::string& error);
  void cancel();
  bool respond_to_prompt(std::string_view id, PromptAction action, std::string_view answer,
                         std::string& error);
  bool steer(std::string_view text, std::string& id, std::string& error);
  bool select_workspace(std::string_view path, std::string& error);
  const std::string& workspace() const;
  const std::string& workspace_error() const;
  const std::vector<AccountTelemetry>& account_telemetry() const;
  Continuation continuation() const;
  bool can_continue() const;
  bool new_chat(std::string& error);
  const std::vector<std::shared_ptr<const RunState>>& earlier_runs() const;
  const std::string& target_workspace() const;
  // A run of any session with this hub works in this folder, above it or below it.
  bool folder_in_use(const std::filesystem::path& folder) const;

  const Config& config() const;
  const std::string& config_error() const;
  bool save_config(const Config&, std::string& error);
  const std::vector<ProviderStatus>& providers() const;
  void refresh_providers();

  std::vector<RunInfo> history() const;    // newest first
  bool open_run(const std::string& id, std::string& error);
 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
}
```

Sessions with the same hub share settings, providers, account usage and saved runs. See
`docs/design/parallel-offices.md`, section 4.

- `submit` looks for providers again, starts the engine, creates the run folder, and
  for a new chat saves `last_workspace`. Errors, first one wins: `A run is already active`,
  `The prompt is empty`, `This conversation cannot be continued`, with `: <reason>` if there
  is one, `Choose a workspace folder` (the folder does not exist), `Another office is running
  agents in <folder>. Wait until that run ends, or choose another folder.`, `No provider is
  available`. It never starts a new conversation in place of a continued one, because the
  agents would act without the context the user expects.
- `continuation` says how the shown chat goes on: `resume` in the lead's own provider
  session, or `replay` with the earlier messages as text, if that session or its provider is
  not there. `can_continue` is true unless the mode is `none`. Continuing uses the workspace
  of the chat, whatever the request says.
- Settings can be saved while busy; they apply from the next run.
- A key found on this machine is redacted from the prompt before anything else.
- `open_run` fails with `A run is active` while busy, `Run not found`, or `This chat is open
  in another office`.

**Saved runs.** `<data_dir>/runs/<id>/events.jsonl`, one event per line, flushed each
`update`. The id is `YYYYMMDD-HHMMSS-<4 hex digits>` in UTC. Lines that are not events
are skipped. A run without `run_finished` is shown as `cancelled`, and so are its
agents that had not ended, unless the run is live in a session with the same hub. If writing fails, the run goes on, with one notice. Nothing
is written to the workspace except by agents.

**Demo mode** uses the real engine with a `ScriptedRunner`, three providers that look
available, a workspace called `C:/Demo/aurora` unless the options name another, and a fixed prompt submitted on the
first `update`. It touches no file, registry key or process. `history` is empty,
`can_continue` is false, `continue_conversation` is ignored, and `save_config` fails with `Not available in demo mode`; `submit` replays the script.
Time zero is the first `update`:

- at 6 s the plan is ready;
- at 12 s and 20 s at least two agents have active turns;
- a message is sent between 24.4 s and 24.8 s, so a screenshot at 25 s shows a beam;
- it includes all six archetypes, all three providers, one question with its answer,
  and one review with blockers, a fix and an approval;
- it ends as `done` between 40 s and 55 s.

Texts should be believable work on a small desktop weather app. No provider's real
output is copied.

## 5. What agents see

### Schemas

Every object has `additionalProperties: false` and lists all its keys as required.
Codex insists on that.

Plan: `{"reply": string, "tasks": [{"id", "title", "role": enum of plan_roles(),
"provider": string, "depends_on": [string], "access": "read"|"write",
"paths": [string], "reviews": [string], "instructions": string}]}`

Report: `{"status": "done"|"waiting"|"failed", "summary": string, "report": string,
"files_changed": [string], "messages": [{"to": string, "kind":
"info"|"question"|"answer", "body": string}], "verdict":
"none"|"approved"|"changes_requested", "findings": [{"task": string, "severity":
"blocker"|"note", "body": string}]}`

### Prompts

The wording is the implementer's, in plain English. These parts must be there.

**Plan**: the user's prompt word for word; available providers by id and label; the
roles, one line each; `max_tasks`; and these rules:

- answer small requests in `reply` with no tasks; use the fewest tasks that cover it;
- instructions must stand alone, because an agent sees only its own task and the
  results of its dependencies;
- share work between providers, and have work reviewed by a different provider than
  the one that wrote it;
- treat the usable ones of `claude`, `codex` and `gemini` as equals for every role, and
  vary who gets which; left out with fewer than two of them;
- writers that may run together need separate `paths`; paths are folders or files
  relative to the workspace;
- anything that needs reviewed work depends on the review, not on the work;
- for software: design, then tests, then implementation, then review.

**First turn of a task**, in this order: role text; then a section that says it wins
over the role text, with the agent's id, its access and paths, that it must not start
other agents or an executor loop, must not commit or push, how to use the report
fields, how to ask a question, and the ids, titles and roles of the other agents; then
results of dependencies (`summary`, `report` cut at 8,000 bytes, and
`files_changed`); then messages; then the instructions word for word. On a Claude-kind
provider without `allow_shell`, a write task is told that it cannot run commands and
must say which checks it did not run. The engine does not know the settings, so
`CliTurnRunner` adds that sentence, to `work` turns with write access only: later turns
resume a session that has read it, and readers never have commands.

**Later turns** hold only what is new: messages, blockers, fix reports, or the errors
of the last answer. **Summary**: status, summary and report (cut at 8,000 bytes) of
each task, `info` messages for the lead, and the request for an answer to the user in
`report`, open points included.

## 6. The app

### Interfaces that can be tested without a window

Pure code in `src/app/`, included as `<app/...>`, library `nexus_ui`, namespace
`nexus::app`. No raylib or ImGui in these headers.

```cpp
// app/app_args.h        includes <string>, <vector>
struct AppArgs {
  bool demo = false;
  std::string screenshot;                  // empty: normal window
  int frames = 1;                          // 1 to 100000
  int width = 1600, height = 900;          // 640x360 to 7680x4320
  std::string select;                      // agent to select, for screenshots
  std::string error;                       // not empty: print it, exit 2
  int offices = 1;                         // 1 to 4, for screenshots
};
AppArgs parse_args(const std::vector<std::string>& args);   // without program name
```

Options: `--demo`, `--screenshot <png>`, `--frames <n>`, `--size <w>x<h>`,
`--select <id>`, `--offices <n>`. Errors: `Unknown option: <x>`, `Missing value for
<option>`, `Invalid value for <option>: <value>`. The first error wins. Only if there is
none: `--offices needs --demo and --screenshot`. An argument that starts
with `--` is never a value, so `--screenshot --demo` gives `Missing value for
--screenshot`.

```cpp
// app/sprite_manifest.h        includes <cstdint>, <map>, <string>, <string_view>, <vector>
struct Sprite {
  std::string file;
  int frame_w = 0, frame_h = 0, frames = 1;
  double fps = 1;
  bool loop = true;
  double anchor_x = 0, anchor_y = 0;
};
struct Manifest { std::map<std::string, Sprite> sprites; std::vector<std::string> warnings; };
Manifest parse_manifest(std::string_view json);
int frame_at(const Sprite&, std::int64_t elapsed_ms);
```

`parse_manifest` never fails. Bad JSON, a `schema` other than 1, or a tile other than
128 by 64 gives no sprites and one warning, the first that fits: `manifest: not valid
JSON`, `manifest: unsupported schema`, `manifest: unsupported tile size`, `manifest: no
sprites object` (`sprites` is missing or not an object). An empty object is fine and
gives no warning. A bad entry is left out with a warning
that starts with its name: missing field, wrong type, size, frames or fps not above
0, or a `file` that is absolute or contains `..`. `frame_at`: `floor(elapsed_ms * fps
/ 1000)`, wrapped if `loop`, else held at the last frame; negative time gives 0.

```cpp
// app/floor_model.h        includes <cstdint>, <optional>, <string>, <vector>, <nexus/events.h>
struct Vec2 { float x = 0, y = 0; };
Vec2 tile_to_world(float c, float r);      // ((c - r) * 64, (c + r) * 32)
Vec2 world_to_tile(Vec2 world);            // the inverse

struct FloorCamera { Vec2 target; float zoom = 1; };          // target: world point at the centre
Vec2 world_to_screen(const FloorCamera&, Vec2 view, Vec2 world);
Vec2 screen_to_world(const FloorCamera&, Vec2 view, Vec2 screen);
FloorCamera zoom_at(FloorCamera, Vec2 view, Vec2 screen, float factor);  // 0.25 to 3
FloorCamera fit_room(Vec2 view);

inline constexpr int kCols = 17, kRows = 13;
struct Desk { std::string agent; int c = 0, r = 0; Vec2 centre; };   // on (c,r) and (c+1,r)
std::vector<Desk> layout_desks(const RunState&);
std::optional<std::string> desk_at(const std::vector<Desk>&, Vec2 world);
std::string agent_sprite(const AgentState&, std::int64_t now_ms);
std::int64_t sprite_elapsed(const AgentState&, std::int64_t now_ms);
```

- `view` is the size of the floor view. `world_to_screen` is
  `(world - target) * zoom + view / 2`. `zoom_at` keeps the world point under
  `screen` where it is, also at the limits.
- `fit_room` shows world x -896 to 1152 and y -200 to 928 completely and centred, with
  zoom at most 1. In a small view its zoom may be below 0.25, but never below 0.01.
- The lower limit of `zoom_at` is 0.25, or the current zoom if that is already smaller.
  So after such a fit, zooming out changes nothing and zooming in goes on smoothly.
- Desks, by index in `RunState::agents`: lead (7,9), then (4,5) (11,5) (4,8) (11,8)
  (4,2) (11,2) (4,11) (11,11) (1,5) (14,5) (1,8) (14,8) (1,2) (14,2) (1,11) (14,11).
  Agents beyond 17 get none. `centre` is `tile_to_world(c + 0.5, r)`, the point `D`
  of `art.md`. The Nexus core stands on columns 7 to 9, rows 5 to 7. These keep a free
  tile between desks, and between desks and the core.
- `desk_at`: the box from `centre + (-112, -166)` to `centre + (112, 40)`. With several
  hits, the greatest `c + r`, then the greatest `c`.
- `agent_sprite` is `agent_<archetype>_<state>`, first rule that fits: `failed` gives
  `error`; talked less than 2,500 ms ago gives `talk`; an active turn `work`; `done`
  gives `done`; else `idle`. `last_talk_ms` 0 means never.
- `sprite_elapsed` goes with the state that `agent_sprite` shows. For `done` it counts,
  without offset, from the later of `status_since_ms` and the end of the last talk
  (`last_talk_ms + 2500`, if there was one). An agent's last message comes with its
  report, so otherwise the animation would be over before it shows. For every other
  state it counts from 0, plus an offset per agent id, so that agents do not move in
  step.

Several rooms on one floor, their bounds, hits, signs and the warp-in are in
`app/office_model.h`, section 5 of `docs/design/parallel-offices.md`. What stands here is one
room, in its own coordinates.

### Drawing the floor

Section 5 of `art.md` is the contract. In the terms used here, with `s` the zoom and
`D` the screen position of `Desk::centre`:

1. **Floor**: draw all tiles once at scale 1, point filtering, into a render texture;
   draw that texture scaled by `s`, bilinear. Redraw it only when the frame of
   `tile_floor_glow` changes. Tiles: `tile_floor_b` where `(c * 7 + r * 5) % 6 == 0`,
   `tile_floor_glow` on column 8 and row 6 outside the core, else `tile_floor_a`.
2. **Walls**: row 0 `wall_segment`, column 0 the same sprite mirrored left to right.
   The anchor is in the middle of the frame, so it does not move.
3. **Items**, sorted by `c + r` of the footprint centre, ties by `c`: core at (8,6),
   desks at (c + 0.5, r), pylons and plants at their tile. At least two of each prop,
   on tiles without desk, core or their neighbours.
4. A desk is one item, drawn in this order: provider mark, the outline of the 2x1
   footprint on the floor round `D`; agent with its anchor at `D + (28, -2) * s`;
   `desk` at `D`; `desk_screen_on` at `D`, only while the agent is in `work` or `talk`.
5. **Above everything**: beams, then labels centred at `D + (28, -166) * s`.

A sprite is placed so that its `anchor` lands on the given point. Alpha is straight,
so normal alpha blending is right. `done` plays once and holds its last frame.

- Empty desks are drawn without agent, mark and screen. With no run, the room is
  still complete and a short invitation stands in the prompt box.
- Label: title, and the current `activity` when zoom is 0.6 or more. Long text is cut
  with `...`. The selected desk has a second, ivory outline.
- A message is a beam of light that travels in an arc from desk to desk for 1.2 s from
  its `sent_ms`: info cyan, question gold, answer violet, findings red.
- Skipped and cancelled agents are drawn at half brightness.
- **Without art**: each missing sprite is replaced by a simple drawn shape of the same
  footprint, with the first letter of the role on agents. A missing file or manifest
  gives one log line, not an error.
- `assets/` is the nearest one found from the folder of the program upwards, at most
  five levels.

### Window

Docked panels around the floor, which has the most room:

| Panel | Content |
|---|---|
| Floor | drag to pan, wheel to zoom at the pointer, click selects, click on nothing deselects, `F` fits all rooms. `New office` in its menu bar; with several, a click on a room makes its office the one that the panels show |
| Command (bottom) | prompt box, workspace with folder chooser, lead choice, "Continue conversation" when possible, Start or Stop. `Ctrl+Enter` starts |
| Tasks (left) | run status and time, plan with status, provider and dependencies; click selects |
| Providers (left) | label, ready or the reason, tokens in this run |
| Agent (right) | without selection: summary, notices, messages. With one: role, provider, status, tokens, instructions, transcript that follows the end unless scrolled up |
| Settings | lead, limits, shell access, per provider: enabled, path, model, effort, key variable name; where the key was found, never the key |
| History | saved runs; opening one shows it on the floor |

- The shell switch says: `Claude, Gemini and DeepSeek agents may run commands without
  asking. Off: every command asks.`
- The folder chooser says: `Agents read and change files here. Choose only folders you
  trust.`
- Closing the window, or an office, during a run or with unsaved files asks first. For
  the window this covers every office.
- Errors from `submit` stand next to the prompt box. The prompt is kept.
- 60 frames a second, 10 when not in focus, near zero work when minimised.
  `Session::update` runs in every case, for every office.
- Panel layout is kept in `<data_dir>/layout.ini`, not in demo or screenshot mode.

**Theme**, from the palette in section 1 of `art.md`. This is the default; the themes Nerazim and
Tal'darim are in `docs/design/themes.md`:

| Use | Name | Hex |
|---|---|---|
| behind the floor, window background | void | `#070B18` |
| panels | obsidian | `#0E1730` |
| fields, table rows, hover | navy | `#1B2A52` |
| buttons, active tab | slate | `#34509A` |
| borders | gold_deep | `#8A5A1E` |
| titles, main button | gold | `#E9B44C` |
| text; secondary text | ivory; ivory_shade | `#E6ECF8`; `#C9D4EE` |
| running, links, focus | cyan | `#35D6FF` |
| selected row, answers | violet | `#8B5CFF` |
| done; failed | success; error | `#6BFFB0`; `#FF4D5E` |

Thin gold lines and cut corners, not heavy frames. No names, logos, fonts or texts
from existing games. Provider colours avoid cyan, gold and violet: claude `#F08A5D`,
codex `#E8E8E8`, gemini `#B18CFF`, deepseek `#4D7CFE`; others take `#7BD88F`, `#FF9EC4`, `#B0B8C8` in
turn. Always with the label, never colour alone.

Text uses `C:/Windows/Fonts/segoeui.ttf`, and `consola.ttf` for transcripts, read at
run time and never copied; if absent, ImGui's own. Letters such as `š` and `ć` must
show, on the floor too.

**Screenshot mode**: hidden window, clock starting at 0 and advancing 1/60 s per
frame, no waiting between frames, saves the last frame, exit 0; if the file cannot be
written, a message and exit 1. Without `--demo` it shows the idle window and never
starts a run.

Files: `main.cpp`, `floor_view`, `panels`, `theme`, `win_shell.cpp` (folder dialog,
program folder; the only file that includes `windows.h`, because its names clash with
raylib) and a manifest with active code page UTF-8 and per-monitor DPI. The program
uses the Windows subsystem with `mainCRTStartup`, so no console opens.

## 7. Build

`CMakeLists.txt`, minimum 3.30 (so FetchContent needs no sub-builds).

| Target | Content |
|---|---|
| `nexus_core` | static, `src/core/**/*.cpp`, include `src/core`, nlohmann/json private |
| `nexus_ui` | static, the pure files of `src/app`, include `src`, links `nexus_core`, json private |
| `nexus` | the program |
| `test_<name>` | one per `tests/test_<name>.cpp`, linked to both libraries, json and doctest; one `add_test` each |
| `<name>` | one per `tests/fakes/<name>.cpp`, a plain program |

- `tests/doctest_main.cpp` holds the main function, built once. Tests get
  `NEXUS_FIXTURES` (`tests/fixtures`) and `NEXUS_FAKES` (folder of the fakes) as
  string definitions with `/`, and depend on all fakes. Sources are globbed with
  `CONFIGURE_DEPENDS`, so the test-writer never edits the build. Run `cmake --preset
  msvc` again after adding or removing a test or fake. An empty or missing
  `tests/` or `src/core/` is fine.
- `/W4 /permissive- /utf-8 /MP4`, no warnings in our code. Libraries are `SYSTEM`.

**Dependencies**: archives with `URL_HASH SHA256=`, no git clones. Hashes computed on
2026-12-24:

| Name | URL | SHA256 |
|---|---|---|
| raylib 6.2 | `https://github.com/raysan5/raylib/archive/refs/tags/6.2.tar.gz` | `df7a13129b1bec9e73a6962efff170beba310ee6eab8f94cd000b7316b4db5ee` |
| imgui | `https://github.com/ocornut/imgui/archive/refs/tags/v1.93.1-docking.tar.gz` | `055a0b9023905e7ad9c0852706a7b19ca4cc8a34e56f4b25732edb9d8efda961` |
| rlImGui | `https://github.com/raylib-extras/rlImGui/archive/5c17e70e98ae9f50ca94bdcad0e3b3536b46a203.tar.gz` | `008e1f8012549c561ae00fce52a5b2c81e3d52604f270cd8ade9ee6d299a166d` |
| json 3.12.0 | `https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz` | `42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa` |
| doctest 2.5.3, one header, `DOWNLOAD_NO_EXTRACT` | `https://raw.githubusercontent.com/doctest/doctest/v2.5.3/doctest/doctest.h` | `cfd518a3ef90f67e1f3ba514df23fb3627437de1a2feeba78cf5062a40021421` |

- `FETCHCONTENT_BASE_DIR` is `<repo>/.deps`, shared by all build trees. Give each
  dependency `BINARY_DIR ${CMAKE_BINARY_DIR}/_deps/<name>-build`, so that trees share
  sources but not build output.
- raylib with `BUILD_EXAMPLES OFF`; imgui and rlImGui (`SOURCE_SUBDIR none`) go into
  one static library with `misc/cpp/imgui_stdlib.cpp`.
- `CMakePresets.json`: configure `msvc` (generator `Visual Studio 18 2026`, x64,
  `build/`); build `debug` and `release`, 4 jobs; test `debug` and `release`, 8 jobs,
  output on failure. With `/MP4` that is at most 16 compilers, the number of threads
  here.
- `.gitignore`: `build/`, `.deps/`.

```
cmake --preset msvc
cmake --build --preset debug
ctest --preset debug
```

No single test program should take more than 10 s, `test_process` 20 s, because a rare
stall at process start remains. Real timeouts in tests are given in
milliseconds through `ProcessSpec`.

## 8. Done checks

Each is a test unless marked **inspect**. Tests never start a real provider, read the
real registry or use the network.

### Core

**plan**

| # | Input | Expected |
|---|---|---|
| P1 | valid plan text; the same inside a `json` fence with words around it; the same between plain words | same plan |
| P1a | the plan in a block opened by the fence and `json title=x`, with `{a}` in the words before and after | same plan |
| P2 | `hello` | `not valid JSON` |
| P3 | `t1` depends on `t2`, `t2` on `t1` | `dependency cycle: t1 -> t2 -> t1` |
| P4 | 9 tasks, `max_tasks` 8 | `too many tasks: 9, at most 8` |
| P5 | each remaining error of section 4 | its exact line |
| P5a | `[1]`; `{}`; `{"reply":"hi"}`; `{"tasks":[],"reply":" "}`; first task with access `rw` | `not valid JSON`; `missing field: tasks`; a plan without tasks; `missing field: tasks`; `wrong type: tasks[0].access` |
| P5b | task 0 without `title` and task 1 with role `x`; then the first fault mended and `t2` with role `x` and path `../y` | only `missing field: tasks[0].title`; then `task t2: unknown role "x"`, `task t2: invalid path "../y"` |
| P5c | second path of a task is `1`; `tasks` is `[7]`; instructions `" \n"` | `wrong type: tasks[0].paths`; `wrong type: tasks[0]`; `task t1: empty instructions` |
| P5d | `t1` with the paths `../p1` to `../p20`; to `../p21`; to `../p25`; a report with 21 messages `{"to":"t2"}` | 20 lines; 20 and `and 1 more`; 20 and `and 5 more`; 20 and `and 1 more` |
| P5e | path `a`, line feed, `b` | `task t1: invalid path "a?b"` |
| P6 | `r1`, role reviewer, access write, `reviews: ["t1"]`, no dependencies | depends on `t1`, access read |
| P7 | `src\app\`, `./src`, `src//a/./b`, `.`, empty, `../x`, `C:/x`, `/x`, `//s/x`, `src/*.cpp` | `src/app`, `src`, `src/a/b`, `""`, `""`, then not allowed for the rest |
| P7a | `src./app`, `src/a.txt.`, `src/a.txt `, `.. `, `...`, `. `, a space, ` src`, `src/ a`, `src::$INDEX_ALLOCATION`, `src/a.txt::$DATA`, `a:b`, `c:/x`, `./C:/x`; `a` with 0x00, 0x09, 0x0A or 0x7F after it | not allowed |
| P7b | `.github/x`, `src/.env`, `a b/c`, `src/a.b.c`, `src/nul` | unchanged |
| P8 | overlap: `src` and `SRC/app`; `src/app` and `src/application`; `[]` and `docs` | yes, no, yes |
| P9 | report `{"status":"waiting"}` | `waiting needs a question` |
| P9a | done report with messages `[{"body":"x"}]`; findings `[{"task":"t1"}]`; messages `[{"to":"t2","body":"x"}]`; message kind `findings` | `missing field: messages[0].to`; `missing field: findings[0].body`; kind `info`; `wrong type: messages[0].kind` |
| P9b | findings `[{"task":"t1","body":"x"}]` with verdict `changes_requested`; with `approved` | blocker; note |
| P10 | both schemas | every object has `additionalProperties` false and requires all its keys |

**events**

| # | Input | Expected |
|---|---|---|
| E1 | one event of every kind, to line and back | equal; the line has no newline |
| E2 | `{"seq":1,"time_ms":5,"kind":"text","agent":"t1","text":"hi","new":1}` | read, unknown key ignored; `{}` and `x` give nullopt |
| E2a | a valid event with `"agent":7`; `"error":"yes"`; `"usage":"x"`; `"message":[]`; `"plan":1`; `"seq":"1"` | nullopt each |
| E2b | text `a`, byte 0xFF, `b`, to line and back | text `a`, U+FFFD, `b` |
| E3 | tool started with ref `a`, then finished with error | one entry, finished, error; `activity` was the label |
| E4 | `m1` sent at 1000 from `t1` to `t2`, delivered at 1500 | `last_talk_ms` 1000 and 1500; one entry each |
| E5 | two usage events for `t1`, one for `t2` | sums per agent and for the run |
| E5a | `t1` becomes `running` at 1000, `running` again at 2000, `done` at 3000; a turn ends with a tool open | `status_since_ms` 1000, 1000, 3000; the tool is finished, no error |
| E5b | `turn_started` with provider `codex`, then with an empty one | `codex` both times |
| E6 | `archetype_for` for each role, and `x` | the table; `implementer` |

**process**, with a fake program

| # | Input | Expected |
|---|---|---|
| R1 | arguments `a b`, `c"d`, `e\`, `f\"g`, empty, `č š`, a JSON schema | the child receives them unchanged |
| R2 | 5 MB on stdin while the child writes 5 MB to stdout and to stderr | ends; all arrives |
| R3 | output in pieces that split `č` and a `\r\n`; a last line without ending | whole lines |
| R4 | child starts a grandchild that sleeps; then stop is requested | `cancelled` within 2 s; both are gone |
| R5 | child exits while a grandchild holds stdout open | returns within 4 s; the grandchild is gone |
| R6 | idle limit 300 ms and a silent child; total limit 500 ms and a chatty one | `idle_timeout`; `total_timeout` |
| R7 | a program that does not exist | `start_failed`, `error` not empty |
| R8 | exit code 3 with text on stderr | `exited`, 3, text in `stderr_tail` |
| R9 | 8 children at once that wait for the end of stdin | all end |
| R9a | 8 starts at once, all stopped at once | all `cancelled` or ended; no child left |
| R10 | a program that is running a child is itself killed | the child is gone within 2 s |

**cli_runner**

| # | Input | Expected |
|---|---|---|
| C1 | extensions `2.1.99`, `2.1.357`, `.2.9.9` and `3.0.0` without the file | `2.1.357` |
| C2 | override set and present; set and missing; on `PATH`; Codex only under local app data | that file; its reason; the `PATH` file; found |
| C3 | key only in the process, only User, only Machine, in all three, in none, empty in the process and set for User | `process`, `user`, `machine`, `process`, unavailable with `No API key: set DEEPSEEK_API_KEY`, `user` |
| C4 | environment for `claude` with every variable of section 4 set | no key, no `ANTHROPIC_*`; `CLAUDE_CONFIG_DIR` kept |
| C5 | same for `deepseek` | base URL, key, models, own config folder; no `CLAUDE_CODE_OAUTH_TOKEN`, no `DEEPSEEK_API_KEY` |
| C6 | same for `codex`, with `deepseek_api_key` in lower case | no key, no `ANTHROPIC_*`, no `OPENAI_API_KEY`; `CODEX_HOME` kept |
| C7 | arguments for: Claude read, write, write with shell, resume, model and effort; Codex new and resumed, read and write | exactly the lists of section 4; none contains `bypass` or `danger` |
| C8 | the recorded Claude, DeepSeek and Codex streams | events and results by the tables; `ok` |
| C9 | recorded API error, unknown session, and `turn.failed` streams | `failed` with `API Error: 400 fake server`; with `No conversation found with session ID: ...`; with `fake server` |
| C9a | `finish` after an idle limit and after a total limit | `timed_out`, `No output`; `timed_out`, `Stopped` |
| C9b | providers `deepseek` with empty `base_url`; `other`, kind claude, nothing else set; `other` with `base_url` only; `claude` with `api_key_env` only; `codex` with `base_url` | unavailable: no service address; no service address; no key variable; no service address; Codex text. A turn on each ends as `unavailable` and the fake CLI was never started. The environment of the four of kind claude has `CLAUDE_CONFIG_DIR` under the data folder |
| C9c | the key disappears between discovery and `start` | `unavailable`, `No API key: set DEEPSEEK_API_KEY`; the fake CLI was never started |
| C10 | made-up lines: status 429, 401; `You've hit your usage limit` | `limited`, `unavailable`, `limited` |
| C11 | broken JSON, unknown types, a tool result nobody asked for | no events, no crash |
| C12 | fake CLI that prints its token on stdout and stderr and exits 1 | the key is in no event; `[redacted]` is |
| C13 | fake CLI that writes only warnings to stderr and a good result | `ok` |
| C14 | runner destroyed with two running turns | returns within 3 s; no child left |
| C15 | a turn that ends, and one that is cancelled | schema file gone; exactly one `finished` each |

**engine**, with `ScriptedRunner` and a clock moved by the test

| # | Situation | Expected |
|---|---|---|
| N1 | plan with a reply and no tasks | `done`; summary is the reply; one turn |
| N2 | `t2` depends on `t1` | `t2` starts after `t1`; its prompt holds the report of `t1`, its own instructions and its role text |
| N3 | two writers on `src/a` and `src/b`; on `src` and `src/a` | together; one after the other |
| N4 | five readers, `max_parallel` 2 | never more than 2 active turns |
| N5 | `t1` waits with a question to `t2`, which is done | `t2` gets a `reply` turn with read access; `t1` gets `continue` with the answer; both resume their session |
| N6 | question to a task that has not started; to `nobody` together with a question to `lead` | lead answers; the first is dropped with `Unknown recipient`, and the task goes on after the other answer |
| N6a | the question of N6 from `t1` to `t3`, not started | `message_sent` has `to` `lead`; the prompt of the lead's `reply` contains `t3` |
| N7 | `t1` and `t2` ask each other | both get answers; run `done` |
| N8 | more waiting reports than `max_questions` | that question is sent, then dropped with `Question limit reached`; the next prompt has the limit text; waiting again fails the task with `Question limit reached` |
| N9 | review with a blocker, then approved | `fix`, then `review`; run `done`; a `findings` message was sent |
| N9a | review `approved` with a blocker; verdict `none` without findings | a `fix` turn; a `repair` turn whose prompt has `a review needs a verdict` |
| N9b | N9 with two reviewers of `t1`, both with blockers | `t1` gets `fix` twice; neither `review` starts before the second fix has ended |
| N9c | the same, first fix fails | no second fix; both reviewers fail with `Fix of t1 failed` |
| N10 | blockers in every review, `max_reviews` 3 | 3 reviews, 2 fixes, `Blockers remain after 3 reviews`; dependents skipped; run `failed` with a summary |
| N11 | unusable plan, then a good one; two unusable plans | goes on; run `failed` |
| N12 | unavailable provider in the plan | moved by the rule; exactly one notice, its `agent` is the task; final provider in `plan_ready` |
| N13 | first turn `limited`; later turn `limited` | starts again elsewhere with the partial-work text for writers; task fails |
| N13a | lead on `claude`; its `summary` ends `limited`; `codex` available | a second `summary` turn on `codex`, empty session, prompt holds the user's prompt and the result of each task; one notice for `lead`; run `done` |
| N13b | first turn of `t1` on `claude` ends `limited`, then `t1` asks `lead`, which is on `claude` | the `reply` turn runs on `codex` in a new session, no turn on `claude` is tried; its prompt holds the user's prompt and the question |
| N13c | `summary` ends `limited` with no other provider | local summary; run `done` if all tasks are |
| N13d | report `failed` with summary `No compiler`; with a blank one | task `failed` with `No compiler`; with `The agent gave no reason` |
| N13e | `claude` is out because of `t2`; `t1`, waiting on `claude`, gets its answer; the `continue` turn is `ok`, or ends `limited` | goes on in its session on `claude`; the task fails |
| N14 | cancel with two active turns | agents `cancelled`; both turns cancelled; `run_finished` last, `active()` then false; no summary turn |
| N15 | summary turn fails | local summary with one line per task |
| N16 | write task reports `docs/x.md`, paths `src` | warning notice that names the file |
| N17 | any run above | applying its events gives the same state as applying them after a trip through lines; `seq` has no gaps |
| N17a | tool result of 2,000 bytes; of 1,996 `a` then `čč`, 2,000 bytes; of 1,996 `a` then `ččč` | unchanged; unchanged; 1,996 `a` then `...` |
| N18 | the only question goes to an unknown recipient | the task continues with a prompt that has `No answer: Unknown recipient. Decide yourself and state the assumption.` |

**config and session**

| # | Situation | Expected |
|---|---|---|
| S1 | no file; broken file; save and load | defaults; defaults and an error, `config.json.bad` after saving; equal |
| S1a | providers `[{"id":"deepseek"}]`; no `providers` key; `[]`; `[{"id":"other"}]` | one entry, equal to the DeepSeek row; all four; none; one with struct defaults, which is unavailable |
| S1b | file `{"schema":1,"providers":[{"id":"codex","enabled":"no"}],"allow_shell":"yes"}`; `[]`; `{"schema":2}`; `{"x": "sk-abc-123` cut off | Codex disabled, shell off, no error; not valid JSON; unsupported schema; not valid JSON, and the error does not contain `sk-abc` |
| S1c | `config.json` is a folder; a locked file, unlocked before `submit` | defaults and the error, no `.bad`, saving fails; the file is unchanged after `submit` |
| S1d | settings locked while loading, then unlocked; `Session::save_config` | saved; `config.json.bad` equals the old file |
| S1e | broken file, and a good one, held open so that it can be read but not replaced; save | fails; `config.json` as before, no `.tmp` in the folder |
| S1f | broken file, `config.json.bad` is a folder; save | fails; `config.json` as before, no `.tmp` |
| S2 | `api_key_env` set to `sk-abc-123` | rejected with the exact text; the value is in neither error nor file |
| S3 | `max_parallel` 99, loaded; and saved | 8; the file holds 8 |
| S3a | `max_parallel` `8.0`, `2.9`, `1e10`, `99999999999999999999999`, `-1e10`, `"3"`, loaded | 8, 2, 8, 8, 1, 4 (the default) |
| S4 | full run through `Session` with fake Claude and Codex programs | `done`; reopened from history it is the same |
| S5 | the same with a fake DeepSeek key that the fake prints and the prompt contains | no file under the data folder holds the key |
| S6 | events file without its end, with one broken line | opens; `cancelled` |
| S7 | demo with a clock moved in steps of 100 ms | the marks of section 4; nothing created on disk |
| S8 | continue after a finished run; continue in a new `Session` | the lead resumes its session; `This conversation cannot be continued`, nothing started |

**Inspect**: one real run with all three providers in a scratch folder: a small file
written by one and reviewed by another, with a question between agents. No child
process is left afterwards, and the DeepSeek key is nowhere under the data folder
(search without printing it). The executor does this once, after review.

### App

| # | Input | Expected |
|---|---|---|
| A1 | `--demo --screenshot a.png --frames 600 --size 1920x1080 --select t1` | all set, no error |
| A2 | `--wat`; `--frames`; `--frames abc`; `--size 10x10`; `--screenshot --demo` | the exact errors; the last is `Missing value for --screenshot` |
| A3 | the example manifest of `art.md`; schema 2; an entry without `anchor`; file `../x.png` | one sprite; none; that one left out, others kept; left out |
| A3a | `sprites` missing; `sprites` is `[]`; `sprites` is `{}` | no sprites in all three; the one warning `manifest: no sprites object`; the same; no warning |
| A4 | 8 frames, 8 fps: at 0, 125, 1000 ms with loop, 5000 ms without, -5 ms | 0, 1, 0, 7, 0 |
| A5 | `tile_to_world(1,0)`, `(0,1)`, and back | (64,32), (-64,32); the inverse within 0.001 |
| A6 | `zoom_at` in, out and past both limits | the point under the pointer moves less than 0.1 px; zoom within 0.25 and 3 |
| A7 | `fit_room` for 1000x700 and 3840x2160 | the whole box is visible; zoom at most 1 |
| A7a | `fit_room` for 300x200; then, from zoom 0.15, `zoom_at` with factor 0.5, 1.2 and 100 | whole box visible, zoom below 0.25; zoom 0.15, 0.18 and 3, the point under the pointer stays |
| A8 | layout for 1, 9 and 20 agents | the slot table; 17 desks at most; adding an agent moves nobody; no desk touches another or the core, corners included |
| A9 | `desk_at` on a centre, on an overlap, on an empty tile | that agent; the front one; none |
| A10 | each rule of `agent_sprite`, for example failed and just talked | the exact name; here `agent_implementer_error` |
| A10a | `done` since 40000: talked at 40000, asked at 42500 and 43250; talked at 30000, asked at 40750; talked at 40000, asked at 41000 | 0 and 750; 750; as every other state, 41000 plus the offset |
| A11 | **test by command**: `nexus.exe --demo --screenshot <png> --frames 900` | exit 0, a 1600x900 PNG, no window, under 60 s |
| A12 | **test by command**: `--wat` | exit 2, message on stderr |

A11 and A12 are run by hand; the tests get no path to the program. `nexus.exe` uses the
Windows subsystem, so PowerShell does not wait for it. This gives the exit code:
`(Start-Process build/Release/nexus.exe -ArgumentList '--wat' -Wait -PassThru).ExitCode`

| # | Input | Expected |
|---|---|---|
| A13 | **inspect**: demo screenshots at frames 60, 720, 1500 and 3600, with and without `assets/floor` | idle room, busy room, a beam, finished run with summary; placeholders without art; nothing overlaps or is cut off |
| A14 | **inspect**: the same with `--select t1` at 1280x720 and 1920x1080 | the transcript is readable; panels fit |
| A15 | **inspect**: normal window | pan, zoom, select, folder dialog, settings, closing during a run |
| A16 | **inspect**: configure a second build folder with `.deps` in place | nothing is downloaded |
| A17 | **inspect**: a screenshot against the drawing rules of section 6 | agents sit behind the right half of their desk, no seams in the floor, walls join, nearer items cover farther ones |

## 9. Order

1. `agent-implementer` writes the headers of section 4 word for word, and
   `frontend-implementer` writes the build files and the headers of section 6. This
   is short and unblocks compiling the tests.
2. The test-writer covers the pure parts first: `plan`, `events`, `app_args`,
   `sprite_manifest`, `floor_model`; then `process`, `cli_runner`, `engine`,
   `config`, `session`.
3. Both sides then build at once. Inside the core: `plan`, `events`, `config`,
   `process`, `turn`, then `cli_runner` and `engine`, then `session` and the demo.
4. The app needs `Session` only to link. Until it exists, build `nexus_ui` and its
   tests; the demo then drives the floor.
5. Art can arrive at any time.

Two reviews: core, then app.

## 10. Out of scope

Voice, several runs at once in one session or in one folder (several offices with folders
of their own are possible), talking to a single agent during a run, other than steering the
lead, approving a plan before it starts, git operations by agents, worktrees per agent, macOS
and Linux, installer, automatic login checks, Codex's own MCP servers (they load from the
user's Codex settings as usual).

## 11. Questions for the user

Work goes on with the recommendation.

1. **May Claude, Gemini and DeepSeek agents run commands without asking?** Codex runs
   them in a sandbox; the Claude and Antigravity CLIs run them without one here. Without it they cannot run builds or
   tests. Recommended: off by default, one switch in the settings.
2. **Which DeepSeek model?** Recommended: `deepseek-flash`, the only one tried.
   `deepseek-v4-pro` costs more and can be entered in the settings.

Settled by the user: Claude leads by default. The prompt bar offers the others. If
Claude is at its usage limit when a run starts, the lead moves to another provider.
