#include <nexus/engine.h>
#include <nexus/provider_order.h>
#include <nexus/payload_filter.h>

#include <algorithm>
#include <cstddef>
#include <deque>
#include <format>
#include <random>
#include <nlohmann/json.hpp>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "platform.h"
#include "text_util.h"
#include "turn_schema.h"

namespace nexus {
namespace {

constexpr std::size_t kToolResultLimit = 2'000;
constexpr std::size_t kTextLimit = 65'536;
constexpr std::size_t kReportLimit = 8'000;

constexpr const char* kFinished = "Recipient has finished";
constexpr const char* kNotStarted = "Recipient has not started";
constexpr const char* kUnknown = "Unknown recipient";
constexpr const char* kQuestionLimit = "Question limit reached";
constexpr const char* kNoProvider = "No provider is available";
constexpr const char* kNotAvailable = "it is not available";

// ---- State of a run ----------------------------------------------------------------

// A message on its way into a prompt.
struct Letter {
  std::string id, from;
  MessageKind kind = MessageKind::info;
  std::string body;
  std::string meant_for;   // a question to the lead that was addressed to somebody else
  bool delivered = false;  // the event was sent
};

struct Turn {
  std::uint64_t id = 0;
  TurnPurpose purpose = TurnPurpose::work;
  TurnPurpose task = TurnPurpose::work;  // what the answer is for: never `repair`
  std::vector<Letter> questions;         // reply: what it answers
  std::vector<Letter> letters;           // everything else that came with it
  std::vector<std::string> errors;       // repair: of the last answer
  std::uint64_t repairing_turn = 0;
  std::vector<std::string> boundary_ids;
  std::string offered;
  bool offer_closed = false;
  bool saw_progress = false;
  std::map<std::string, PayloadFilter> filters;
  bool retried_session = false, approval_timed_out = false;
  std::string user_answer;
  bool pinned_to_asker = false;
  bool cut_off = false;                  // another agent may have left partial work
};

// What an agent asked one recipient, and what came back.
struct Asked {
  std::string to, body;
  bool settled = false;
  std::string answer;
  std::string message;  // id of the answer, empty if it is not a message
};

struct Agent {
  PlanTask task;  // the lead has only id, title and role
  std::string provider, session;
  TaskStatus status = TaskStatus::pending;
  std::string summary;  // text of the last task_status
  std::string report;   // of its own work, not of replies
  std::vector<std::string> files;

  std::optional<Turn> user_question;
  std::optional<Turn> active;
  std::optional<Turn> again;      // a repair or a fresh start: goes before anything else
  std::vector<Letter> inbox;      // for the next turn
  std::vector<Letter> to_answer;  // for the next reply turn

  std::vector<Asked> asked;       // not empty: waits for answers
  int waits = 0;                  // reports with status `waiting`

  bool holds_paths = false;
  std::deque<Letter> fixes;       // blockers, one entry per fix turn to come
  bool fixing = false;
  int reviews = 0;                // reviews that left blockers
  std::vector<std::string> fixers;  // who was sent the blockers of the last review

  bool is_lead() const { return task.id == "lead"; }
  bool needs_fixing() const { return fixing || !fixes.empty(); }
};

struct SteeringResponse {
  std::string id, ack;
  std::vector<OutMessage> forwards;
};

struct PromptRecord {
  UserPrompt prompt;
  std::string handle;  // populated only for native approvals
};

struct Run {
  bool active = false;
  bool planned = false;
  bool cancelling = false;
  bool ended = false;  // run_finished is in `events`
  std::vector<PromptRecord> prompts;
  RunRequest request;
  std::vector<ProviderStatus> providers;
  Limits limits;
  std::set<std::string> out;  // providers that reached a limit
  std::vector<Agent> agents;  // the lead, then plan order. Fixed after the plan
  std::vector<Event> events;
  std::int64_t seq = 0;
  int messages = 0;
  std::vector<SteeringEntry> steering;
  std::vector<std::pair<std::string, OutMessage>> plan_forwards;
  bool resuming_plan = false;
  bool summarizing = false;
};

bool has_ended(TaskStatus status) {
  return status != TaskStatus::pending && status != TaskStatus::running &&
         status != TaskStatus::waiting;
}
bool ended_badly(TaskStatus status) { return has_ended(status) && status != TaskStatus::done; }

bool contains(const std::vector<std::string>& items, const std::string& item) {
  return std::find(items.begin(), items.end(), item) != items.end();
}

bool blank(std::string_view text) { return trim(text).empty(); }

using nlohmann::json;

std::string engine_uuid() {
  std::random_device random;
  std::uniform_int_distribution<std::uint32_t> bits;
  const auto a = bits(random), b = bits(random), c = bits(random), d = bits(random);
  return std::format("{:08x}-{:04x}-{:04x}-{:04x}-{:04x}{:08x}", a, b >> 16,
                     (b & 0x0fffu) | 0x4000u, (c >> 18) | 0x8000u, c & 0xffffu, d);
}

bool valid_answer_text(std::string_view text) {
  return utf8_from_wide(wide_from_utf8(text)) == text &&
         std::ranges::none_of(text, [](unsigned char ch) {
           return ch < 0x20 && ch != '\t' && ch != '\r' && ch != '\n';
         });
}

constexpr std::string_view kUserQuestionRules =
    "Use the required string `user_question` when you need the desktop user's input. "
    "Otherwise use an empty string. A plan with a question has an empty reply and no tasks. "
    "A report with a question uses status waiting and contains no inter-agent questions. "
    "The Nexus will resume this turn's task when the user answers.";

std::string steering_block(const SteeringEntry& entry) {
  return "[Nexus steering " + entry.id + "]\n" + entry.body;
}

constexpr std::string_view kLeadSteeringRules =
    "Use the required `steering` array for [Nexus steering ID] inputs. For each handled ID, "
    "give a nonblank `ack` for the user and a `forward` array of `to` task IDs and nonblank "
    "`body` strings. Leave the array empty when there is no new direction. Forward within "
    "the existing task scope, access, and review rules. Review blockers retain precedence.";

bool parse_steering(const json& doc, std::vector<SteeringResponse>& responses) {
  if (!doc.contains("steering")) return true;
  const auto& items = doc["steering"];
  if (!items.is_array()) return false;
  for (const json& item : items) {
    if (!item.is_object() || item.size() != 3 || !item.contains("id") || !item["id"].is_string() ||
        !item.contains("ack") || !item["ack"].is_string() || blank(item["ack"].get_ref<const std::string&>()) ||
        !item.contains("forward") || !item["forward"].is_array()) return false;
    auto& response = responses.emplace_back();
    response.id = item["id"].get<std::string>();
    response.ack = item["ack"].get<std::string>();
    for (const json& forward : item["forward"]) {
      if (!forward.is_object() || forward.size() != 2 || !forward.contains("to") ||
          !forward["to"].is_string() || !forward.contains("body") || !forward["body"].is_string() ||
          blank(forward["body"].get_ref<const std::string&>())) return false;
      response.forwards.push_back({forward["to"].get<std::string>(), MessageKind::info,
                                   forward["body"].get<std::string>()});
    }
  }
  return true;
}


std::string no_answer(const std::string& reason) {
  return "No answer: " + reason + ". Decide yourself and state the assumption.";
}

std::string moved_text(const std::string& from, const std::string& to, const std::string& reason) {
  return "Moved from " + from + " to " + to + ": " + reason;
}

// ---- Prompts -------------------------------------------------------------------------

std::string section(const std::string& title, const std::string& body) {
  return "## " + title + "\n\n" + body + "\n\n";
}

std::string joined(const std::vector<std::string>& items) {
  std::string out;
  for (const std::string& item : items) out += (out.empty() ? "" : ", ") + item;
  return out;
}

std::string bullets(const std::vector<std::string>& items) {
  std::string out;
  for (const std::string& item : items) out += (out.empty() ? "- " : "\n- ") + item;
  return out;
}

std::string name_of(const Agent& agent) {
  return "`" + agent.task.id + "` \"" + agent.task.title + "\" (" + agent.task.role + ")";
}

std::string role_line(const std::string& role) {
  static const std::vector<std::pair<std::string, std::string>> lines = {
      {"designer", "turns a request into a design that others can build and test"},
      {"test-writer", "writes tests from the design, not from the code"},
      {"reviewer", "reviews the work of other tasks; the only role that can use `reviews`"},
      {"agent-implementer", "builds agents, automation and background programs"},
      {"ai-implementer", "builds features that use AI models"},
      {"backend-implementer", "builds services, storage and background jobs"},
      {"frontend-implementer", "builds desktop, mobile and other user interfaces"},
      {"web-server-implementer", "builds the server side of web apps"},
      {"web-ui-implementer", "builds the browser side of web apps"},
      {"general", "anything that fits no other role, such as research or writing"},
      {"blender-designer", "designs 3D scenes, assets and animation"},
      {"blender-implementer", "builds 3D scenes, assets and renders with Blender"}};
  for (const auto& [name, text] : lines) {
    if (name == role) return "`" + role + "`: " + text;
  }
  return "`" + role + "`";
}

// The rule that keeps the lead from typecasting a provider. Empty with fewer than two equals.
std::string equal_providers_rule(const std::vector<const ProviderStatus*>& providers) {
  std::vector<std::string> equals;
  for (const ProviderStatus* provider : providers) {
    if (provider->id == "claude" || provider->id == "codex" || provider->id == "gemini") {
      equals.push_back("`" + provider->id + "`");
    }
  }
  if (equals.size() < 2) return {};
  const std::string last = equals.back();
  equals.pop_back();
  return "Treat " + joined(equals) + " and " + last +
         " as equals: any of them can take any role, including design, implementation and "
         "review. Do not limit one of them to tests or other minor work, and vary who gets "
         "which role from plan to plan.";
}

bool multi_folder(const Run& run) { return !run.request.folders.empty(); }

std::string workspace_folders_section(const Run& run) {
  if (!multi_folder(run)) return {};
  const std::string main_path = forward_slashes(path_to_utf8(run.request.workspace));
  std::size_t main_index = 0;
  for (std::size_t i = 0; i < run.request.folders.size(); ++i) {
    if (same_path_name(forward_slashes(run.request.folders[i].path), main_path)) {
      main_index = i;
      break;
    }
  }
  std::vector<std::string> items;
  items.reserve(run.request.folders.size());
  for (std::size_t i = 0; i < run.request.folders.size(); ++i) {
    const WorkspaceFolder& folder = run.request.folders[i];
    std::string line = "`" + folder.name + "`: " + forward_slashes(folder.path);
    if (i == main_index) line += " (working directory)";
    items.push_back(std::move(line));
  }
  return section(
      "Workspace folders",
      "The workspace has " + std::to_string(run.request.folders.size()) +
          " folders. In plans and reports, a path starts with the name of its folder, such as `" +
          run.request.folders[main_index].name + "/<path>`.\n\n" + bullets(items) +
          "\n\nUse absolute paths in your tools. Before you work in a folder, read the `AGENTS.md` "
          "or `CLAUDE.md` at its top, if there is one.");
}

std::string plan_prompt(const Run& run, const std::vector<const ProviderStatus*>& providers) {
  const bool several = multi_folder(run);
  std::vector<std::string> available, roles;
  for (const ProviderStatus* provider : providers) {
    available.push_back("`" + provider->id + "`: " + provider->label);
  }
  for (const std::string& role : plan_roles()) roles.push_back(role_line(role));

  std::string out =
      std::string(
          "You lead a team of agents in the Nexus, a program that runs agents of several providers ") +
      (several ? "on one workspace with several folders" : "on one workspace folder") +
      ". Plan the request below. The Nexus then runs the tasks of your "
      "plan, carries messages between the agents, and asks you for the final answer when all "
      "have ended. In this turn you can only read files. Do not start agents yourself.\n\n";
  if (run.request.context.empty() && !run.request.lead_session.empty() &&
      run.agents.front().session.empty()) {
    out +=
        "The request continues a conversation that another provider had with the user. You cannot "
        "see it. If the request makes no sense without it, say so in `reply`.\n\n";
  }
  out += workspace_folders_section(run);
  out += section("Request of the user", run.request.prompt);
  out += section("Providers", bullets(available));
  out += section("Roles", bullets(roles));
  std::vector<std::string> rules = {
      "Answer small requests yourself in `reply`, with no tasks. Otherwise use the fewest "
      "tasks that cover the request, at most " +
          std::to_string(run.limits.max_tasks) + ".",
      "Instructions must stand alone: an agent sees only its own task and the results of "
      "the tasks it depends on, not the request of the user and not this plan.",
      "Share the work between the providers. Have work reviewed by a different provider "
      "than the one that wrote it."};
  if (std::string equals = equal_providers_rule(providers); !equals.empty()) {
    rules.push_back(std::move(equals));
  }
  rules.insert(
      rules.end(),
      {several ? "Writers that may run at the same time need separate `paths`. Paths are folders "
                 "or files and start with the name of a workspace folder. The name alone means "
                 "that whole folder. An empty list means all folders."
               : "Writers that may run at the same time need separate `paths`. Paths are folders "
                 "or files relative to the workspace. An empty list means the whole workspace.",
       "A task that needs reviewed work depends on the review, not on the work.",
       "For software: design, then tests, then implementation, then review."});
  out += section("Rules", bullets(rules));
  out += section(
      "Your answer",
      "One JSON object and nothing around it:\n"
      "{\"reply\": text, \"tasks\": [{\"id\", \"title\", \"role\", \"provider\", "
      "\"depends_on\": [ids], \"access\": \"read\" or \"write\", \"paths\": [paths], "
      "\"reviews\": [ids], \"instructions\": text}]}\n\n" +
          bullets({"`reply`: the answer to the user if there are no tasks, else empty.",
                   "`id`: short, lower case, such as `t1`. Not `lead`.",
                   "`provider`: one of the ids above, or empty if any will do.",
                   "`access`: `write` only for a task that changes files.",
                   "`reviews`: for a `reviewer`, the tasks whose work it reviews. The Nexus sends "
                   "its blockers to their authors and lets it look again."}));
  return out;
}

const std::string& report_rules(bool several) {
  static const auto make = [](bool multi) {
    return "End your turn with one JSON object and nothing around it, with all of these fields:\n\n" +
           bullets(
               {"`status`: `done`; `waiting` if you cannot go on without an answer to a question; "
                "`failed` if the task cannot be done.",
                "`summary`: one or two sentences. If the task failed, the reason.",
                "`report`: the full result, for agents that build on it and see nothing else of "
                "your work. Say which checks you ran and which you did not.",
                std::string("`files_changed`: every file you created, changed or deleted, ") +
                    (multi ? "starting with the name of its workspace folder."
                           : "relative to the workspace."),
                "`messages`: a list of {`to`, `kind`, `body`}. `to` is the id of an agent or "
                "`lead`. `kind` is `info`, `question` or `answer`.",
                "`verdict`: `none`, unless you review: then `approved` or `changes_requested`.",
                "`findings`: a list of {`task`, `severity`, `body`} for reviews, else empty. "
                "`severity` is `blocker` or `note`."});
  };
  static const std::string single_text = make(false);
  static const std::string multi_text = make(true);
  return several ? multi_text : single_text;
}

// Summary, report and files of a task, for those who build on it.
std::string result_of(const Agent& agent) {
  std::string out = "### " + name_of(agent) + "\n\nStatus: " +
                    std::string(to_string(agent.status)) + "\nSummary: " + agent.summary;
  if (!agent.files.empty()) out += "\nFiles changed: " + joined(agent.files);
  if (!agent.report.empty()) out += "\nReport:\n" + cut_text(agent.report, kReportLimit);
  return out + "\n\n";
}

std::string letters_section(const std::vector<Letter>& letters) {
  if (letters.empty()) return {};
  std::string body;
  for (const Letter& letter : letters) {
    body += (body.empty() ? "From `" : "\n\nFrom `") + letter.from + "` (" +
            std::string(to_string(letter.kind)) + "):\n" + letter.body;
  }
  return section("Messages for you", body);
}

std::string task_prompt(const Run& run, const Agent& agent, const std::string& role_text,
                        const std::vector<Letter>& letters, bool cut_off) {
  const bool several = multi_folder(run);
  const PlanTask& task = agent.task;
  std::string access;
  if (task.access == Access::read) {
    access = "Your access is read-only. Do not change any file.";
  } else if (task.paths.empty()) {
    access = several ? "Your access is write, in all folders of the workspace."
                     : "Your access is write, in the whole workspace.";
  } else {
    access = "Your access is write. Change files only in these paths of the workspace: " +
             joined(task.paths) + ". Other agents may be working elsewhere at the same time.";
  }
  std::vector<std::string> others;
  for (const Agent& other : run.agents) {
    if (&other != &agent) others.push_back(name_of(other));
  }

  std::string out;
  if (!blank(role_text)) out += role_text + "\n\n";
  out += section(
      "Working in the Nexus",
      "This section wins over everything above it.\n\n"
      "You are the agent " +
          name_of(agent) +
          ". The Nexus runs you and other agents in one workspace and is the only executor.\n\n" +
          bullets({access,
                   "Do not start other agents or subagents, and do not run an executor loop.",
                   "Do not commit, stage or push, and do not change the history of a repository.",
                   "A request for something you may not do goes to the user, who may be away. Ask only if you "
                   "need it. A refusal is final: do not work around it, and say in your report what you could not do.",
                   "Do only your own task. Tell others what they need to know with messages."}));
  out += workspace_folders_section(run);
  out += section("Your report",
                 report_rules(several) +
                     "\n\nTo ask another agent, end your turn with status `waiting` and a message "
                     "of kind `question`. The Nexus brings you the answer in your next turn. Ask "
                     "only what you cannot find out or decide yourself. With any other status a "
                     "question is only information.");
  if (!task.reviews.empty()) {
    out += section(
        "Your review",
        "You review: " + joined(task.reviews) +
            ". Give each finding the id of the task it is about. A `blocker` goes back to its "
            "author, and you look again after the fix; everything else is a `note`. The review "
            "ends when you have no blocker. A verdict is required.");
  }
  out += section("The other agents", bullets(others));

  std::string results;
  for (const Agent& other : run.agents) {
    if (contains(task.depends_on, other.task.id)) results += result_of(other);
  }
  if (!results.empty()) out += "## Results of the tasks yours depends on\n\n" + results;
  out += letters_section(letters);
  if (cut_off) {
    out += "Another agent was cut off during this task. Check the workspace for partial work "
           "first.\n\n";
  }
  return out + "## Your task\n\n" + task.instructions;
}

std::string continue_prompt(const Agent& agent) {
  std::string out;
  for (const Asked& asked : agent.asked) {
    out += section("Your question to `" + asked.to + "`",
                   asked.body + "\n\nThe answer:\n" + asked.answer);
  }
  return out + "Go on with your task. End with a report on the whole task, because it replaces "
               "earlier ones.\n\n";
}

std::string reply_prompt(const Run& run, const Agent& agent, const Turn& turn) {
  const auto name = [&](const std::string& id) {
    for (const Agent& other : run.agents) {
      if (other.task.id == id) return name_of(other);
    }
    return "`" + id + "`";
  };
  std::string out =
      "Other agents ask you something. This turn is only for the answers: change no files, and "
      "do not go on with other work.\n\n";
  for (const Letter& question : turn.questions) {
    std::string body = question.body;
    if (!question.meant_for.empty()) {
      body += "\n\nThis was meant for " + name(question.meant_for) +
              ", which cannot answer now. Answer in its place.";
    }
    out += section("Question from " + name(question.from), body);
  }
  out +=
      "Answer each agent with a message of kind `answer` to its id. If one answer serves all, you "
      "can put it in `report` instead. Use status `done`. You cannot ask back in this turn.\n\n";
  // The lead has only made a plan so far.
  if (agent.is_lead()) out += section("Your report", report_rules(multi_folder(run)));
  return out;
}

std::string fix_prompt(const Letter& blockers) {
  return section("Blockers from `" + blockers.from + "`", blockers.body) +
         "The review of your work found these blockers. Fix them, and nothing else. If you think "
         "one is wrong, say why in your report. End with a report on the whole task that says "
         "what you did about each blocker, because it replaces your earlier one.\n\n";
}

std::string review_prompt(const Run& run, const Agent& reviewer) {
  std::string out = "The authors have worked on your blockers. Their reports:\n\n";
  for (const Agent& agent : run.agents) {
    if (contains(reviewer.fixers, agent.task.id)) out += result_of(agent);
  }
  return out +
         "Review again. Check that your blockers are fixed and that the fixes broke nothing. End "
         "with a report and a verdict, as before.\n\n";
}

std::string repair_prompt(const Turn& turn, bool lead) {
  return "The Nexus could not use your last answer:\n\n" + bullets(turn.errors) +
         "\n\nGive the whole answer again with these errors mended. Do no other work and change "
         "no files. Answer with one JSON object and nothing around it. It must follow this "
         "schema:\n\n" +
         turn_schema(turn.task, lead) + "\n\n";
}

std::string summary_prompt(const Run& run) {
  std::string out = "All tasks have ended. Their results:\n\n";
  for (const Agent& agent : run.agents) {
    if (!agent.is_lead()) out += result_of(agent);
  }
  return out +
         "Write the final answer to the user in `report`: what was done, what was found, and "
         "every open point, such as failed or skipped tasks and checks that nobody ran. The user "
         "sees only this text. Use status `done`. You cannot ask questions in this turn.\n\n" +
         section("Your report", report_rules(multi_folder(run)));
}

// What a lead has to know when it takes over in the middle of a run.
std::string takeover_prompt(const Run& run) {
  const bool several = multi_folder(run);
  std::string tasks;
  for (const Agent& agent : run.agents) {
    if (agent.is_lead()) continue;
    tasks += (tasks.empty() ? "- " : "\n- ") + name_of(agent) + ": " +
             std::string(to_string(agent.status));
    if (!agent.summary.empty()) tasks += ". " + agent.summary;
  }
  return std::string(
             "You take over as the lead of a team of agents in the Nexus, a program that runs "
             "agents of several providers ") +
         (several ? "on one workspace with several folders" : "on one workspace folder") +
         ". You can only read files, and you must not start agents yourself.\n\n" +
         workspace_folders_section(run) +
         section("Request of the user", run.request.prompt) + section("Tasks so far", tasks);
}

// ---- Results -------------------------------------------------------------------------

std::string local_summary(const Run& run) {
  std::string out;
  for (const Agent& agent : run.agents) {
    if (agent.is_lead()) continue;
    std::string text = agent.summary;
    std::replace_if(text.begin(), text.end(), [](char c) { return c == '\r' || c == '\n'; }, ' ');
    out += (out.empty() ? "" : "\n") + agent.task.id + " " + agent.task.title + ": " +
           std::string(to_string(agent.status)) + ". " + text;
  }
  return out;
}

// Models often report absolute paths, although they are asked for relative ones.
std::string relative_to(const std::filesystem::path& workspace, std::string file) {
  std::string folder = forward_slashes(path_to_utf8(workspace));
  file = forward_slashes(file);
  while (folder.ends_with('/')) folder.pop_back();
  if (!folder.empty() && file.size() > folder.size() && file[folder.size()] == '/' &&
      same_path_name(std::string_view(file).substr(0, folder.size()), folder)) {
    file.erase(0, folder.size() + 1);
  }
  return file;
}

bool has_blocker(const Report& report) {
  return std::any_of(report.findings.begin(), report.findings.end(),
                     [](const Finding& finding) { return finding.blocker; });
}

bool lacks_verdict(const Agent& agent, const Report& report) {
  return !agent.task.reviews.empty() && report.status == ReportStatus::done &&
         report.verdict == Verdict::none && !has_blocker(report);
}

// Lower goes first. A plan or a summary never has a rival.
int rank(TurnPurpose purpose) {
  switch (purpose) {
    case TurnPurpose::reply: return 0;
    case TurnPurpose::repair: return 1;
    case TurnPurpose::continue_: return 2;
    case TurnPurpose::fix: return 3;
    case TurnPurpose::review: return 4;
    default: return 5;
  }
}

Event event_of(EventKind kind, const std::string& agent = {}) {
  Event event;
  event.kind = kind;
  event.agent = agent;
  return event;
}

}  // namespace

// ---- Engine --------------------------------------------------------------------------

struct Engine::Impl {
  EngineDeps deps;
  std::uint64_t last_turn = 0;  // ids are never used twice
  const std::string instance = engine_uuid();
  std::uint64_t run_counter = 0;
  Run run;

  // ---- Events

  void emit(Event event) {
    event.seq = ++run.seq;
    event.time_ms = deps.now_ms();
    event.text = cut_text(std::move(event.text), event.kind == EventKind::tool_finished
                                                     ? kToolResultLimit
                                                     : kTextLimit);
    if (event.message) event.message->body = cut_text(std::move(event.message->body), kTextLimit);
    run.events.push_back(std::move(event));
  }

  void emit_status(RunStatus status) {
    Event event = event_of(EventKind::run_status);
    event.run_status = status;
    emit(std::move(event));
  }

  void chat_notice(const std::string& text) {
    auto event = event_of(EventKind::notice);
    event.text = text;
    emit(std::move(event));
  }

  void notice(const Agent& agent, const std::string& text) {
    Event event = event_of(EventKind::notice, agent.task.id);
    event.text = text;
    emit(std::move(event));
  }

  void set_status(Agent& agent, TaskStatus status, const std::string& text = {}) {
    if (agent.status == status) return;
    agent.status = status;
    agent.summary = text;
    Event event = event_of(EventKind::task_status, agent.task.id);
    event.status = status;
    event.provider = agent.provider;
    event.text = text;
    emit(std::move(event));
  }

  // Gives the id of the message.
  std::string send(const std::string& from, const std::string& to, MessageKind kind,
                   const std::string& body, const std::string& steering_id = {}) {
    const std::string id = "m" + std::to_string(++run.messages);
    Event event = event_of(EventKind::message_sent);
    event.message = Message{id, from, to, kind, body, steering_id};
    emit(std::move(event));
    return id;
  }

  void deliver(const std::string& message) {
    Event event = event_of(EventKind::message_delivered);
    event.ref = message;
    emit(std::move(event));
  }

  void drop(const std::string& message, const char* reason) {
    Event event = event_of(EventKind::message_dropped);
    event.ref = message;
    event.text = reason;
    emit(std::move(event));
  }

  template <class Letters>
  void drop_all(Letters& letters) {
    for (const Letter& letter : std::exchange(letters, {})) drop(letter.id, kFinished);
  }

  // ---- Lookups

  Agent& lead() { return run.agents.front(); }

  Agent* find(const std::string& id) {
    for (Agent& agent : run.agents) {
      if (agent.task.id == id) return &agent;
    }
    return nullptr;
  }

  bool all_tasks(bool (*test)(TaskStatus)) const {
    return std::all_of(run.agents.begin() + 1, run.agents.end(),
                       [&](const Agent& agent) { return !agent.user_question && test(agent.status); });
  }

  int active_turns() const {
    return static_cast<int>(
        std::count_if(run.agents.begin(), run.agents.end(),
                      [](const Agent& agent) { return agent.active.has_value(); }));
  }

  // ---- User prompts

  void emit_prompt(EventKind kind, const UserPrompt& prompt) {
    Event event = event_of(kind, prompt.agent);
    event.provider = prompt.provider;
    event.turn = prompt.turn;
    event.prompt = prompt;
    emit(std::move(event));
  }

  void open_prompt(const Agent& agent, std::uint64_t turn, UserPrompt prompt,
                          std::string handle = {}) {
    prompt.id = instance + "-" + std::to_string(run_counter) + "-p" +
                std::to_string(run.prompts.size() + 1);
    prompt.agent = agent.task.id;
    prompt.provider = agent.provider;
    prompt.turn = turn;
    prompt.state = PromptState::pending;
    if (deps.redact) {
      prompt.text = deps.redact(prompt.text);
      prompt.cwd = deps.redact(prompt.cwd);
    }
    emit_prompt(EventKind::prompt_opened, prompt);
    run.prompts.push_back({std::move(prompt), std::move(handle)});
  }

  void change_prompt(UserPrompt& prompt, PromptState state) {
    prompt.state = state;
    if (state != PromptState::submitted) {
      prompt.text.clear();
      prompt.cwd.clear();
      prompt.deadline_ms = 0;
    }
    emit_prompt(EventKind::prompt_changed, prompt);
  }

  void approval_event(Agent& agent, const TurnEvent& event) {
    if (!event.prompt || event.ref.empty() || event.prompt->kind == PromptKind::question) return;
    auto record = std::ranges::find_if(run.prompts, [&](const PromptRecord& value) {
      return value.prompt.turn == event.turn && value.handle == event.ref;
    });
    if (event.kind == TurnEventKind::approval_opened) {
      if (!run.cancelling && record == run.prompts.end()) {
        const auto& prompt = *event.prompt;
        if (agent.active->approval_timed_out) {
          deps.runner->respond_to_approval(event.turn, event.ref, ApprovalDecision::deny);
          notice(agent, "No one answered an earlier request in this turn");
        } else if (deps.redact && (deps.redact(prompt.text) != prompt.text ||
                            deps.redact(prompt.cwd) != prompt.cwd)) {
          deps.runner->respond_to_approval(event.turn, event.ref, ApprovalDecision::deny);
          notice(agent, "Refused without asking: the request contained a secret");
        } else {
          open_prompt(agent, event.turn, prompt, event.ref);
        }
      }
    } else if (record != run.prompts.end() && record->prompt.kind == event.prompt->kind &&
               (record->prompt.state == PromptState::pending ||
                record->prompt.state == PromptState::submitted) &&
               event.prompt->state != PromptState::pending &&
               event.prompt->state != PromptState::submitted) {
      if (event.prompt->state == PromptState::timed_out) agent.active->approval_timed_out = true;
      change_prompt(record->prompt, event.prompt->state);
    }
  }

  void ask_user(Agent& agent, Turn turn, const std::string& question) {
    if (++agent.waits > run.limits.max_questions)
      return turn_failed(agent, turn, kQuestionLimit);
    UserPrompt prompt;
    prompt.kind = PromptKind::question;
    prompt.text = question;
    prompt.deadline_ms = deps.now_ms() + 300'000;
    open_prompt(agent, turn.id, std::move(prompt));
    turn.pinned_to_asker = true;
    agent.user_question = std::move(turn);
    if (agent.is_lead() || agent.user_question->task != TurnPurpose::reply)
      set_status(agent, TaskStatus::waiting, "Waiting for user answer");
  }

  void expire_questions() {
    const auto now = deps.now_ms();
    for (auto& [prompt, handle] : run.prompts) {
      if (prompt.kind != PromptKind::question || prompt.state != PromptState::pending ||
          now < prompt.deadline_ms) continue;
      change_prompt(prompt, PromptState::timed_out);
      Agent& agent = *find(prompt.agent);
      auto waiting = std::exchange(agent.user_question, std::nullopt);
      turn_failed(agent, *waiting, "User answer timed out");
      if (run.ended) break;
    }
  }

  bool respond_to_prompt(std::string_view id, PromptAction action, std::string_view answer,
                         std::string& error) {
    const auto reject = [&](const char* reason) {
      error = reason;
      return false;
    };
    if (!run.active || run.ended) return reject("No active run");
    if (run.cancelling) return reject("Run is stopping");
    auto record = std::ranges::find_if(run.prompts, [&](const PromptRecord& p) {
      return p.prompt.id == id;
    });
    if (record == run.prompts.end() || record->prompt.state != PromptState::pending)
      return reject("Prompt is no longer pending");

    UserPrompt& prompt = record->prompt;
    const bool question = prompt.kind == PromptKind::question;
    // Approval deadlines are estimates. The runner owns their monotonic clock.
    if (question && deps.now_ms() >= prompt.deadline_ms)
      return reject("Prompt is no longer pending");
    if (question ? action != PromptAction::answer :
                   (action != PromptAction::approve_once && action != PromptAction::deny))
      return reject("Action does not match prompt");
    if (question) {
      const auto trimmed = trim(answer);
      if (trimmed.empty() && std::ranges::all_of(answer, [](char ch) {
            return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
          })) return reject("Answer is empty");
      if (!valid_answer_text(answer)) return reject("Answer is invalid");
      if (answer.size() > 4096) return reject("Answer is too long");
      Agent& agent = *find(prompt.agent);
      auto waiting = std::exchange(agent.user_question, std::nullopt);
      const std::string clean = deps.redact ? deps.redact(trimmed) : std::string(trimmed);
      waiting->user_answer = nlohmann::ordered_json{{"id", prompt.id}, {"answer", clean}}.dump(
          -1, ' ', false, json::error_handler_t::replace);
      agent.again = std::move(*waiting);
      change_prompt(prompt, PromptState::answered);
    } else {
      if (!answer.empty()) return reject("Unexpected answer");
      if (!deps.runner->respond_to_approval(prompt.turn, record->handle,
              action == PromptAction::approve_once ? ApprovalDecision::approve_once
                                                    : ApprovalDecision::deny))
        return reject("Provider request is no longer pending");
      change_prompt(prompt, PromptState::submitted);
    }
    error.clear();
    return true;
  }

  // ---- Steering

  bool steering_queued() const {
    return std::ranges::any_of(run.steering, [](const SteeringEntry& entry) {
      return entry.state == SteeringState::queued;
    });
  }

  void steering_event(SteeringEntry& entry, EventKind kind, SteeringState state,
                      std::string_view text, std::uint64_t turn = 0,
                      const std::string& provider = {}) {
    entry.state = state;
    if (turn) entry.turn = turn;
    if (!provider.empty()) entry.provider = provider;
    entry.detail = state == SteeringState::queued ? std::string() : std::string(text);
    Event event = event_of(kind, "lead");
    event.ref = entry.id;
    event.text = text;
    event.turn = entry.turn;
    event.provider = entry.provider;
    emit(std::move(event));
  }

  bool steer(std::string_view text, std::string& id, std::string& error) {
    id.clear();
    error.clear();
    if (!run.active || run.ended) error = "No active run";
    else if (run.cancelling) error = "Run is stopping";
    else if (blank(text)) error = "The steering message is empty";
    else if (text.size() > 16384) error = "Steering message exceeds 16384 bytes";
    else if (std::ranges::count_if(run.steering, [](const SteeringEntry& entry) {
               return entry.state == SteeringState::queued || entry.state == SteeringState::delivered;
             }) >= 32) error = "Too many steering messages queued";
    if (!error.empty()) return false;

    auto& entry = run.steering.emplace_back();
    entry.id = id = "s" + std::to_string(run.steering.size());
    entry.body = deps.redact ? deps.redact(text) : std::string(text);
    steering_event(entry, EventKind::steering_queued, SteeringState::queued, entry.body);
    return true;
  }

  void offer_steering() {
    if (run.cancelling || run.ended || !lead().active) return;
    Turn& turn = *lead().active;
    if (turn.offer_closed || !turn.offered.empty()) return;
    for (const SteeringEntry& entry : run.steering) {
      if (entry.state != SteeringState::queued) continue;
      const auto offer = deps.runner->steer(turn.id, entry.id, steering_block(entry));
      if (offer == SteerOffer::submitted) turn.offered = entry.id;
      if (offer == SteerOffer::unsupported) turn.offer_closed = true;
      return;
    }
  }

  void resolve_offer(Agent& agent, TurnEventKind kind, std::string_view id) {
    if (!agent.is_lead() || id.empty() || id != agent.active->offered) return;
    Turn& turn = *agent.active;
    turn.filters.clear();
    turn.offered.clear();
    auto entry = std::ranges::find(run.steering, id, &SteeringEntry::id);
    if (entry == run.steering.end()) return;
    if (kind == TurnEventKind::steer_accepted) {
      steering_event(*entry, EventKind::steering_delivered, SteeringState::delivered, {},
                     turn.id, agent.provider);
      turn.saw_progress = true;
    } else if (kind == TurnEventKind::steer_uncertain) {
      steering_event(*entry, EventKind::steering_uncertain, SteeringState::uncertain,
                     "Delivery could not be confirmed", turn.id, agent.provider);
    } else {
      // The exact turn rejected this input. Leave it at the head of the queue.
      turn.offer_closed = true;
    }
  }

  void drop_queued(const char* reason) {
    for (SteeringEntry& entry : run.steering) {
      if (entry.state == SteeringState::queued) {
        steering_event(entry, EventKind::steering_dropped, SteeringState::dropped, reason);
      }
    }
  }

  bool awaiting_routing() const {
    const Agent& agent = run.agents.front();
    const Turn* turn = agent.active ? &*agent.active : agent.again ? &*agent.again : nullptr;
    if (agent.user_question) return false;
    if (steering_queued()) return true;
    if (!turn) return false;
    return turn->task == TurnPurpose::steer || std::ranges::any_of(run.steering, [&](const auto& entry) {
      return (entry.state == SteeringState::delivered || entry.state == SteeringState::uncertain) &&
             (entry.turn == turn->id || entry.turn == turn->repairing_turn);
    });
  }

  void accept_steering(const Agent& agent, const Turn& turn,
                       const std::vector<SteeringResponse>& responses) {
    std::set<std::string> handled;
    std::vector<const SteeringResponse*> accepted;
    for (const auto& response : responses) {
      const auto entry = std::ranges::find(run.steering, response.id, &SteeringEntry::id);
      if (entry == run.steering.end() ||
          (entry->state != SteeringState::delivered && entry->state != SteeringState::uncertain) ||
          (entry->turn != turn.id && entry->turn != turn.repairing_turn) ||
          !handled.insert(response.id).second) {
        notice(agent, "Unknown or already handled steering id: " + response.id);
      } else {
        accepted.push_back(&response);
      }
    }

    for (auto& entry : run.steering) {
      if (entry.turn != turn.id && entry.turn != turn.repairing_turn) continue;
      const auto response = std::ranges::find(accepted, entry.id, &SteeringResponse::id);
      if (response != accepted.end()) {
        steering_event(entry, EventKind::steering_acknowledged, SteeringState::acknowledged,
                       (*response)->ack);
        for (const OutMessage& forward : (*response)->forwards) {
          if (!run.planned) run.plan_forwards.emplace_back(entry.id, forward);
          else route("lead", forward, entry.id);
        }
      } else if (entry.state == SteeringState::delivered) {
        steering_event(entry, EventKind::steering_unacknowledged, SteeringState::unacknowledged,
                       "Lead did not acknowledge");
      }
    }
  }

  void settle_failed_delivery(const Agent& agent, const Turn& turn, bool definite_miss,
                              bool response_received = false) {
    for (auto& entry : run.steering) {
      if (entry.state != SteeringState::delivered ||
          (entry.turn != turn.id && entry.turn != turn.repairing_turn)) continue;
      const bool boundary = entry.turn == turn.id && contains(turn.boundary_ids, entry.id);
      if (definite_miss && boundary) {
        steering_event(entry, EventKind::steering_queued, SteeringState::queued, entry.body,
                       turn.id, agent.provider);
      } else if (boundary && !response_received) {
        steering_event(entry, EventKind::steering_uncertain, SteeringState::uncertain,
                       "Delivery could not be confirmed");
      } else {
        steering_event(entry, EventKind::steering_unacknowledged, SteeringState::unacknowledged,
                       "Lead did not acknowledge");
      }
    }
  }

  // ---- Providers

  std::vector<const ProviderStatus*> usable_providers() const {
    std::vector<const ProviderStatus*> usable;
    for (const ProviderStatus& provider : run.providers) {
      if (provider.available && !run.out.contains(provider.id)) usable.push_back(&provider);
    }
    return usable;
  }

  bool usable(const std::string& id) const {
    const auto all = usable_providers();
    return std::any_of(all.begin(), all.end(),
                       [&](const ProviderStatus* provider) { return provider->id == id; });
  }

  bool assign_provider(Agent& agent) {
    auto candidates = fallback_providers(run.providers, run.out, agent.provider, agent.is_lead());
    if (candidates.empty()) return false;
    agent.provider = std::move(candidates.front());
    return true;
  }

  bool move(Agent& agent, const std::string& reason) {
    const std::string from = agent.provider;
    if (!assign_provider(agent)) return false;
    if (!agent.session.empty()) {
      agent.session.clear();
      emit(event_of(EventKind::session, agent.task.id));  // the old one stays behind
    }
    notice(agent, moved_text(from, agent.provider, reason));
    return true;
  }

  // ---- Messages

  // Sends an info or an unasked answer.
  void route(const std::string& from, const OutMessage& message, const std::string& steering_id = {}) {
    const MessageKind kind =
        message.kind == MessageKind::question ? MessageKind::info : message.kind;
    const std::string id = send(from, message.to, kind, message.body, steering_id);
    Agent* target = find(message.to);
    if (!target) {
      drop(id, kUnknown);
    } else if (has_ended(target->status)) {
      drop(id, kFinished);
    } else if (target->status == TaskStatus::pending && kind == MessageKind::answer) {
      drop(id, kNotStarted);
    } else {
      target->inbox.push_back({id, from, kind, message.body, {}, false});
    }
  }

  void ask(Agent& asker, const OutMessage& question, bool over_limit) {
    Agent* target = find(question.to);
    std::string to = question.to;
    std::string meant_for;
    if (target && (target->status == TaskStatus::pending || ended_badly(target->status))) {
      meant_for = to;
      to = "lead";
      target = &lead();
    }
    const std::string id = send(asker.task.id, to, MessageKind::question, question.body);
    if (over_limit || !target) {
      drop(id, over_limit ? kQuestionLimit : kUnknown);
      const std::string answer =
          over_limit ? std::string(kQuestionLimit) + ". Decide yourself and state the assumption."
                     : no_answer(kUnknown);
      asker.asked.push_back({to, question.body, true, answer, {}});
      return;
    }
    target->to_answer.push_back(
        {id, asker.task.id, MessageKind::question, question.body, meant_for, false});
    // One recipient gives one answer, however much it was asked.
    for (Asked& earlier : asker.asked) {
      if (earlier.to != to || earlier.settled) continue;
      earlier.body += "\n\n" + question.body;
      return;
    }
    asker.asked.push_back({to, question.body, false, {}, {}});
  }

  void settle(const std::string& asker, const std::string& recipient, const std::string& answer,
              const std::string& message = {}) {
    for (Asked& asked : find(asker)->asked) {
      if (asked.to != recipient || asked.settled) continue;
      asked.settled = true;
      asked.answer = answer;
      asked.message = message;
    }
  }

  void refuse(const std::vector<Letter>& questions, const Agent& recipient,
              const std::string& reason) {
    for (const Letter& question : questions) {
      settle(question.from, recipient.task.id, no_answer(reason));
    }
  }

  // ---- How agents end

  void end(Agent& agent, TaskStatus status, const std::string& text) {
    set_status(agent, status, text);
    agent.holds_paths = false;
    drop_all(agent.inbox);
  }

  void complete(Agent& agent, const std::string& summary) {
    agent.fixing = false;
    agent.holds_paths = false;
    if (agent.fixes.empty()) {
      end(agent, TaskStatus::done, summary);
    } else {
      agent.summary = summary;  // it stays `running` until the last fix is done
    }
  }

  static bool waits_for_fixes(const Agent& agent) {
    return agent.status == TaskStatus::waiting && agent.asked.empty();
  }

  void fail(Agent& agent, const std::string& reason) {
    end(agent, TaskStatus::failed, reason);
    agent.asked.clear();
    refuse(agent.to_answer, agent, kFinished);
    drop_all(agent.to_answer);

    if (!agent.needs_fixing()) return;
    agent.fixing = false;
    drop_all(agent.fixes);
    for (Agent& reviewer : run.agents) {
      if (reviewer.is_lead() || !waits_for_fixes(reviewer)) continue;
      if (!contains(reviewer.task.reviews, agent.task.id)) continue;
      fail(reviewer, "Fix of " + agent.task.id + " failed");
    }
  }

  void skip_blocked() {
    for (bool changed = true; changed;) {
      changed = false;
      for (Agent& agent : run.agents) {
        if (agent.is_lead() || agent.status != TaskStatus::pending) continue;
        const auto& needs = agent.task.depends_on;
        const auto lost = std::find_if(needs.begin(), needs.end(), [&](const std::string& id) {
          return ended_badly(find(id)->status);
        });
        if (lost == needs.end()) continue;
        end(agent, TaskStatus::skipped, "Dependency " + *lost + " did not finish");
        changed = true;
      }
    }
  }

  void finish_run(RunStatus status, const std::string& summary) {
    const TaskStatus own = status == RunStatus::done     ? TaskStatus::done
                           : status == RunStatus::failed ? TaskStatus::failed
                                                         : TaskStatus::cancelled;
    drop_queued(status == RunStatus::cancelled ? "Run cancelled" : "Lead unavailable");
    end(lead(), own, std::string(first_line(summary)));
    Event event = event_of(EventKind::run_finished);
    event.run_status = status;
    event.text = summary;
    emit(std::move(event));
    run.ended = true;
  }

  void finish_tasks(const std::string& summary) {
    const bool good = all_tasks([](TaskStatus status) { return status == TaskStatus::done; });
    finish_run(good ? RunStatus::done : RunStatus::failed, summary);
  }

  // ---- Scheduling

  bool paths_free(const Agent& agent) const {
    if (agent.task.access == Access::read) return true;
    return std::none_of(run.agents.begin(), run.agents.end(), [&](const Agent& other) {
      return &other != &agent && other.holds_paths &&
             scopes_overlap(run.request.folders, other.task.paths, agent.task.paths);
    });
  }

  // The turn that this agent could start now.
  std::optional<TurnPurpose> ready(const Agent& agent) {
    const auto when = [](bool condition, TurnPurpose purpose) {
      return condition ? std::optional(purpose) : std::nullopt;
    };
    if (agent.active || agent.user_question) return std::nullopt;
    if (agent.again) return agent.again->purpose;
    if (!agent.to_answer.empty()) return TurnPurpose::reply;
    if (agent.is_lead()) {
      if (run.planned && all_tasks(has_ended) && active_turns() == 0) return TurnPurpose::summary;
      return when(steering_queued(), TurnPurpose::steer);
    }
    const auto& needs = agent.task.depends_on;
    const auto& reviews = agent.task.reviews;
    switch (agent.status) {
      case TaskStatus::pending:
        return when(std::all_of(needs.begin(), needs.end(),
                                [&](const std::string& id) {
                                  return find(id)->status == TaskStatus::done;
                                }) &&
                        paths_free(agent),
                    TurnPurpose::work);
      case TaskStatus::running:
        return when(!agent.fixing && !agent.fixes.empty() && paths_free(agent), TurnPurpose::fix);
      case TaskStatus::waiting:
        if (waits_for_fixes(agent)) {
          return when(std::none_of(reviews.begin(), reviews.end(),
                                   [&](const std::string& id) { return find(id)->needs_fixing(); }),
                      TurnPurpose::review);
        }
        return when(std::all_of(agent.asked.begin(), agent.asked.end(),
                                [](const Asked& asked) { return asked.settled; }),
                    TurnPurpose::continue_);
      default:
        return std::nullopt;
    }
  }

  // Starts every turn that can start.
  void advance() {
    if (run.cancelling && !run.ended && active_turns() == 0) finish_run(RunStatus::cancelled, {});
    while (!run.cancelling && !run.ended &&
           active_turns() < std::max(run.limits.max_parallel, 1)) {
      skip_blocked();
      Agent* next = nullptr;
      TurnPurpose purpose = TurnPurpose::work;
      const bool gated = awaiting_routing();
      for (Agent& agent : run.agents) {
        if (gated && !agent.is_lead()) continue;
        const std::optional<TurnPurpose> possible = ready(agent);
        if (!possible || (next && rank(*possible) >= rank(purpose))) continue;
        next = &agent;
        purpose = *possible;
      }
      if (!next) return;
      start_turn(*next, purpose);
    }
  }

  // ---- Turns

  void start_turn(Agent& agent, TurnPurpose purpose) {
    Turn turn;
    if (agent.again) {
      turn = *std::exchange(agent.again, std::nullopt);
    } else {
      turn.purpose = turn.task = purpose;
      if (purpose == TurnPurpose::reply) turn.questions = std::exchange(agent.to_answer, {});
    }

    if (turn.pinned_to_asker && (agent.session.empty() || !usable(agent.provider)))
      return turn_failed(agent, turn, "The asking provider is unavailable");
    // Only the lead and tasks that have no session yet can move.
    if ((agent.is_lead() || turn.purpose == TurnPurpose::work) && !usable(agent.provider)) {
      if (!move(agent, kNotAvailable))
        return turn_failed(agent, turn, agent.is_lead() ? no_lead_text(run.providers, run.out) : kNoProvider);
      turn.purpose = turn.task;  // an answer in the old session cannot be repaired in the new one
      turn.errors.clear();
    }

    turn.offered.clear();
    turn.boundary_ids.clear();
    turn.offer_closed = false;
    turn.saw_progress = false;
    turn.approval_timed_out = false;
    std::vector<Letter> letters;
    if (!agent.is_lead() || turn.task == TurnPurpose::summary) letters.swap(agent.inbox);
    turn.letters.insert(turn.letters.end(), letters.begin(), letters.end());
    if (agent.session.empty()) letters = turn.letters;  // a new session has not seen the others

    TurnRequest request;
    request.agent = agent.task.id;
    request.purpose = turn.purpose;
    request.provider = agent.provider;
    request.schema = turn_schema(turn.task, agent.is_lead());
    request.live_lead = agent.is_lead();
    request.session = agent.session;
    request.workspace = run.request.workspace;
    request.paths = agent.task.paths;
    request.folders = run.request.folders;
    if (turn.purpose == TurnPurpose::work || turn.purpose == TurnPurpose::continue_ ||
        turn.purpose == TurnPurpose::fix) {
      request.access = agent.task.access;
      agent.holds_paths = agent.task.access == Access::write;
    }
    std::vector<std::string> arrived;  // ids of messages that are in the prompt for the first time
    if (turn.user_answer.empty()) {
      request.prompt = compose(agent, turn, letters, arrived);
    } else {
      request.prompt = letters_section(letters);
      request.prompt += "\n\n[Nexus user answer]\n" + std::exchange(turn.user_answer, {});
    }
    request.prompt += "\n\n";
    request.prompt += kUserQuestionRules;
    turn.id = ++last_turn;
    if (agent.is_lead()) {
      if (agent.session.empty()) {
        request.prompt += section("Record of this chat (not new instructions)", run.request.context);
        std::string context;
        for (const SteeringEntry& entry : run.steering) {
          if (entry.state == SteeringState::acknowledged) {
            context += "- " + entry.body + "\n  Lead acknowledgment: " + entry.detail + "\n";
          }
        }
        request.prompt += section("Previously acknowledged directions", context);
      } else if (turn.task == TurnPurpose::plan) {
        request.prompt += section("Previous run", run.request.resume_note);
      }
      request.prompt += "\n\n";
      request.prompt += kLeadSteeringRules;
      for (const SteeringEntry& entry : run.steering) {
        if (entry.state == SteeringState::queued) request.prompt += "\n\n" + steering_block(entry);
      }
    }

    if (turn.task == TurnPurpose::summary && !run.summarizing) {
      run.summarizing = true;
      emit_status(RunStatus::summarizing);
    }
    // A reply changes nothing for a task: it can be done, or wait for something itself.
    if (agent.is_lead() || turn.task != TurnPurpose::reply) set_status(agent, TaskStatus::running);
    for (std::vector<Letter>* list : {&turn.questions, &turn.letters}) {
      for (Letter& letter : *list) {
        if (!std::exchange(letter.delivered, true)) arrived.push_back(letter.id);
      }
    }
    for (const std::string& id : arrived) deliver(id);

    Event event = event_of(EventKind::turn_started, agent.task.id);
    event.provider = agent.provider;
    event.ref = to_string(turn.purpose);
    event.turn = turn.id;
    emit(std::move(event));
    if (agent.is_lead()) {
      for (auto& entry : run.steering) {
        if (entry.state == SteeringState::queued) {
          turn.boundary_ids.push_back(entry.id);
          steering_event(entry, EventKind::steering_delivered, SteeringState::delivered, {},
                         turn.id, agent.provider);
        }
      }
    }
    agent.active = std::move(turn);
    if (deps.redact) request.prompt = deps.redact(request.prompt);
    deps.runner->start(agent.active->id, request);
  }

  // Writes the prompt, and takes what goes into it out of the agent.
  std::string compose(Agent& agent, const Turn& turn, const std::vector<Letter>& letters,
                      std::vector<std::string>& arrived) {
    std::string prompt;
    if (agent.is_lead() && agent.session.empty() && turn.task != TurnPurpose::plan) {
      prompt = takeover_prompt(run);
    }
    if (turn.purpose != TurnPurpose::work) prompt += letters_section(letters);
    switch (turn.purpose) {
      case TurnPurpose::plan:
        prompt = plan_prompt(run, usable_providers());
        if (run.resuming_plan) {
          prompt += "\n\nReturn a replacement plan that handles the new user directions. "
                    "No tasks from your earlier plan have been dispatched.";
        }
        return prompt;
      case TurnPurpose::work:
        return task_prompt(run, agent,
                           deps.role_text ? deps.role_text(agent.task.role) : std::string(),
                           letters, turn.cut_off);
      case TurnPurpose::continue_:
        prompt += continue_prompt(agent);
        for (const Asked& asked : std::exchange(agent.asked, {})) {
          if (!asked.message.empty()) arrived.push_back(asked.message);
        }
        break;
      case TurnPurpose::reply:
        prompt += reply_prompt(run, agent, turn);
        break;
      case TurnPurpose::fix:
        prompt += fix_prompt(agent.fixes.front());
        arrived.push_back(agent.fixes.front().id);
        agent.fixes.pop_front();
        agent.fixing = true;
        break;
      case TurnPurpose::review:
        prompt += review_prompt(run, agent);
        break;
      case TurnPurpose::repair:
        prompt += repair_prompt(turn, agent.is_lead());
        break;
      case TurnPurpose::summary:
        prompt += summary_prompt(run);
        break;
      case TurnPurpose::steer:
        prompt += "Handle the new user directions for the active run. Keep the published plan, "
                  "task ownership and reviews in place. Do no work on the workspace and do not "
                  "answer outstanding agent questions from this turn. Use status done.\n\n" +
                  section("Your report", report_rules(multi_folder(run)));
        break;
    }
    return prompt;
  }

  void on_turn_event(TurnEvent& in) {
    const auto agent = std::find_if(run.agents.begin(), run.agents.end(), [&](const Agent& a) {
      return a.active && a.active->id == in.turn;
    });
    if (agent == run.agents.end()) return;
    const auto pass = [&](EventKind kind) {
      Event event = event_of(kind, agent->task.id);
      event.text = std::move(in.text);
      event.ref = std::move(in.ref);
      event.error = in.error;
      event.turn = in.turn;
      event.provider = agent->provider;
      if (kind == EventKind::usage) event.usage = in.usage;
      if (kind == EventKind::tokens) event.tokens = in.tokens;
      if (kind == EventKind::model) event.model = std::move(in.model);
      emit(std::move(event));
    };
    switch (in.kind) {
      case TurnEventKind::text_delta:
      case TurnEventKind::text:
      case TurnEventKind::tool_started:
      case TurnEventKind::tool_finished:
      case TurnEventKind::tokens:
      case TurnEventKind::usage:
        agent->active->saw_progress = true;
        break;
      default: break;
    }
    switch (in.kind) {
      case TurnEventKind::steer_accepted:
      case TurnEventKind::steer_retry:
      case TurnEventKind::steer_uncertain:
        return resolve_offer(*agent, in.kind, in.ref);
      case TurnEventKind::text_delta: {
        in.text = agent->active->filters[in.ref].feed(in.text);
        if (in.text.empty()) return;
        return pass(EventKind::text_delta);
      }
      case TurnEventKind::tokens: return pass(EventKind::tokens);
      case TurnEventKind::model: return pass(EventKind::model);
      case TurnEventKind::session:
        agent->session = in.ref;
        return pass(EventKind::session);
      case TurnEventKind::text:
        agent->active->filters.erase(in.ref);
        // Only prompt metadata is persisted. Any prose already streamed before
        // the structured section remains in the transcript.
        if (contains_user_question(in.text)) return;
        return pass(EventKind::text);
      case TurnEventKind::tool_started: return pass(EventKind::tool_started);
      case TurnEventKind::tool_finished: return pass(EventKind::tool_finished);
      case TurnEventKind::usage: return pass(EventKind::usage);
      case TurnEventKind::notice: return pass(EventKind::notice);
      case TurnEventKind::approval_opened:
      case TurnEventKind::approval_closed: return approval_event(*agent, in);
      case TurnEventKind::finished: return on_finished(*agent, in);
    }
  }

  void on_finished(Agent& agent, const TurnEvent& in) {
    if (!agent.active->offered.empty()) {
      const std::string id = agent.active->offered;
      resolve_offer(agent, TurnEventKind::steer_uncertain, id);
    }
    Turn turn = *std::exchange(agent.active, std::nullopt);
    for (auto& [ref, filter] : turn.filters) {
      auto text = filter.finish();
      if (text.empty()) continue;
      auto delta = event_of(EventKind::text_delta, agent.task.id);
      delta.turn = turn.id;
      delta.provider = agent.provider;
      delta.ref = ref;
      delta.text = std::move(text);
      emit(std::move(delta));
    }
    turn.filters.clear();
    for (auto& [prompt, handle] : run.prompts) {
      if (prompt.turn != turn.id || handle.empty()) continue;
      if (prompt.state == PromptState::submitted) change_prompt(prompt, PromptState::uncertain);
      if (prompt.state == PromptState::pending)
        change_prompt(prompt, run.cancelling ? PromptState::cancelled : PromptState::withdrawn);
    }
    const std::string reason = blank(in.text) ? std::string("The turn failed") : in.text;
    Event event = event_of(EventKind::turn_finished, agent.task.id);
    event.turn = turn.id;
    event.provider = agent.provider;
    event.ref = to_string(turn.purpose);
    event.error = in.outcome != TurnOutcome::ok &&
                  !(run.cancelling && in.outcome == TurnOutcome::cancelled);
    if (event.error) event.text = reason;
    emit(std::move(event));
    if (run.cancelling) return;
    if (agent.is_lead() && in.session_lost && turn.purpose == TurnPurpose::plan &&
        !turn.retried_session && !run.request.lead_session.empty()) {
      agent.session.clear();
      Event session = event_of(EventKind::session, agent.task.id);
      emit(std::move(session));
      turn.retried_session = true;
      agent.again = std::move(turn);
      chat_notice("The provider no longer has this session. The earlier messages were sent as text.");
      return;
    }
    if (agent.is_lead() && in.outcome != TurnOutcome::ok) {
      const bool start_rejected = !turn.saw_progress &&
                                 (in.outcome == TurnOutcome::unavailable || in.outcome == TurnOutcome::limited);
      settle_failed_delivery(agent, turn, start_rejected);
    }

    switch (in.outcome) {
      case TurnOutcome::ok: return on_answer(agent, std::move(turn), in.result);
      case TurnOutcome::unavailable:
      case TurnOutcome::limited: return on_provider_lost(agent, std::move(turn), reason);
      default: return turn_failed(agent, turn, reason);
    }
  }

  void on_provider_lost(Agent& agent, Turn turn, const std::string& reason) {
    run.out.insert(agent.provider);
    if (turn.pinned_to_asker) return turn_failed(agent, turn, "The asking provider is unavailable");
    const bool can_move = agent.is_lead() ? turn.purpose != TurnPurpose::repair
                                          : turn.purpose == TurnPurpose::work;
    if (!can_move || !move(agent, reason)) {
      if (can_move && agent.is_lead()) {
        const auto text = no_lead_text(run.providers, run.out);
        if (text != kNoProvider) return turn_failed(agent, turn, reason + ". " + text);
      }
      return turn_failed(agent, turn, reason);
    }
    if (agent.is_lead()) turn.repairing_turn = 0;
    turn.cut_off = agent.task.access == Access::write;
    agent.again = std::move(turn);
  }

  void turn_failed(Agent& agent, const Turn& turn, const std::string& reason) {
    if (agent.is_lead()) {
      settle_failed_delivery(agent, turn, false, true);
      for (const auto& [id, forward] : std::exchange(run.plan_forwards, {})) route("lead", forward, id);
    }
    switch (turn.task) {
      case TurnPurpose::steer:
        drop_queued("Lead unavailable");
        notice(agent, reason);
        set_status(agent, TaskStatus::waiting);
        return;
      case TurnPurpose::plan:
        return finish_run(RunStatus::failed, "Planning failed: " + reason);
      case TurnPurpose::summary:
        return finish_tasks(local_summary(run));
      case TurnPurpose::reply:
        refuse(turn.questions, agent, reason);
        if (agent.is_lead()) set_status(agent, TaskStatus::waiting);
        return;
      default:
        return fail(agent, reason);
    }
  }

  // ---- Answers

  void on_answer(Agent& agent, Turn turn, const std::string& text) {
    std::vector<std::string> errors;
    std::vector<SteeringResponse> responses;
    std::string_view answer = text;
    if (agent.is_lead()) {
      json doc = json::parse(answer, nullptr, false);
      if (doc.is_discarded()) {
        const auto open = answer.rfind("```json");
        if (open != answer.npos) {
          const auto start = answer.find('\n', open);
          if (start != answer.npos) {
            const auto close = answer.find("```", start);
            answer = answer.substr(start, close == answer.npos ? answer.npos : close - start);
            doc = json::parse(answer, nullptr, false);
          }
        }
      }
      if (doc.is_discarded()) {
        answer = text;
        const auto first = answer.find('{'), last = answer.rfind('}');
        if (first != answer.npos && last != answer.npos && last >= first) {
          answer = answer.substr(first, last - first + 1);
          doc = json::parse(answer, nullptr, false);
        }
      }
      if (!doc.is_discarded() && !parse_steering(doc, responses)) errors.push_back("invalid steering");
    }
    if (errors.empty() && turn.task == TurnPurpose::plan) {
      PlanRules rules;
      for (const ProviderStatus& provider : run.providers) rules.providers.push_back(provider.id);
      rules.max_tasks = run.limits.max_tasks;
      for (const WorkspaceFolder& folder : run.request.folders) rules.folders.push_back(folder.name);
      if (std::optional<Plan> plan = parse_plan(answer, rules, errors)) {
        if (!run.request.folders.empty()) {
          for (PlanTask& task : plan->tasks) {
            std::vector<std::string> normalized;
            for (const std::string& path : task.paths) {
              const std::string named = name_path(run.request.folders, path);
              if (!contains(normalized, named)) normalized.push_back(named);
            }
            task.paths = std::move(normalized);
          }
        }
        accept_steering(agent, turn, responses);
        if (!plan->user_question.empty())
          return ask_user(agent, std::move(turn), plan->user_question);
        if (steering_queued()) {
          run.resuming_plan = true;
          return resume(agent, TurnPurpose::plan);
        }
        return on_plan(std::move(*plan));
      }
    } else if (errors.empty()) {
      if (const std::optional<Report> report = parse_report(answer, errors)) {
        const bool blocking = !agent.task.reviews.empty() && has_blocker(*report) &&
                              turn.task != TurnPurpose::reply;
        if (!report->user_question.empty()) {
          if (agent.is_lead()) accept_steering(agent, turn, responses);
          if (turn.task != TurnPurpose::reply) record_files(agent, *report);
          if (blocking) return on_blockers(agent, *report);
          for (const OutMessage& message : report->messages) route(agent.task.id, message);
          return ask_user(agent, std::move(turn), report->user_question);
        }
        if (turn.task == TurnPurpose::steer && report->status != ReportStatus::done) {
          errors.push_back("a steering turn needs status done");
        } else if (lacks_verdict(agent, *report) && turn.task != TurnPurpose::reply) {
          errors.push_back("a review needs a verdict");
        } else {
          if (agent.is_lead()) accept_steering(agent, turn, responses);
          if (turn.task == TurnPurpose::steer) {
            for (const OutMessage& message : report->messages) {
              if (message.kind == MessageKind::info) route("lead", message);
            }
            return set_status(agent, TaskStatus::waiting);
          }
          if (turn.task == TurnPurpose::reply) return on_reply(agent, turn, *report);
          if (turn.task == TurnPurpose::summary) {
            if (steering_queued()) return resume(agent, TurnPurpose::summary);
            return on_summary(*report);
          }
          Event event = event_of(EventKind::agent_report, agent.task.id);
          event.turn = turn.id;
          event.provider = agent.provider;
          event.report = *report;
          emit(std::move(event));
          return on_report(agent, *report);
        }
      }
    }
    if (turn.purpose == TurnPurpose::repair || turn.repairing_turn) {
      return turn_failed(agent, turn, "Unusable answer: " + errors.front());
    }
    turn.repairing_turn = turn.id;
    turn.purpose = TurnPurpose::repair;
    turn.errors = std::move(errors);
    agent.again = std::move(turn);
  }

  void resume(Agent& agent, TurnPurpose purpose) {
    agent.again.emplace();
    agent.again->purpose = agent.again->task = purpose;
  }

  void on_plan(Plan plan) {
    const std::string reply = plan.reply;
    const bool empty = plan.tasks.empty();
    for (const PlanTask& task : plan.tasks) {
      Agent agent;
      agent.task = task;
      agent.provider = task.provider;
      run.agents.push_back(std::move(agent));
    }
    std::vector<std::string> from;  // the provider each task had to leave, or ""
    for (PlanTask& task : plan.tasks) {
      Agent& agent = *find(task.id);
      const bool moved = !usable(task.provider) && assign_provider(agent);
      from.push_back(moved ? task.provider : "");
      task.provider = agent.provider;
    }
    Event event = event_of(EventKind::plan_ready);
    event.plan = std::move(plan);
    emit(std::move(event));
    // The agents exist from here on, so a notice finds its agent.
    for (std::size_t i = 0; i < from.size(); ++i) {
      const Agent& agent = run.agents[i + 1];
      if (!from[i].empty()) notice(agent, moved_text(from[i], agent.provider, kNotAvailable));
    }
    for (const auto& [id, forward] : std::exchange(run.plan_forwards, {})) route("lead", forward, id);
    if (empty) return finish_run(RunStatus::done, reply);
    run.planned = true;
    emit_status(RunStatus::running);
    set_status(lead(), TaskStatus::waiting);
  }

  void on_summary(const Report& report) {
    for (const OutMessage& message : report.messages) route("lead", message);
    const std::string& text = blank(report.report) ? report.summary : report.report;
    finish_tasks(blank(text) ? local_summary(run) : text);
  }

  void on_reply(Agent& agent, const Turn& turn, const Report& report) {
    const std::string& me = agent.task.id;
    std::vector<OutMessage> messages = report.messages;
    std::vector<std::string> answered;
    for (const Letter& question : turn.questions) {
      const std::string& asker = question.from;
      if (contains(answered, asker)) continue;
      answered.push_back(asker);
      std::string answer = blank(report.report) ? report.summary : report.report;
      const auto own = std::find_if(messages.begin(), messages.end(),
                                    [&](const OutMessage& m) { return m.to == asker; });
      if (own != messages.end()) {
        answer = own->body;
        messages.erase(own);
      }
      if (blank(answer)) {
        settle(asker, me, no_answer("The reply was empty"));
      } else {
        settle(asker, me, answer, send(me, asker, MessageKind::answer, answer));
      }
    }
    for (const OutMessage& message : messages) route(me, message);
    if (agent.is_lead()) set_status(agent, TaskStatus::waiting);
  }

  void record_files(Agent& agent, const Report& report) {
    const bool several = multi_folder(run);
    for (const std::string& reported : report.files_changed) {
      const std::string file = several ? name_path(run.request.folders, reported)
                                       : relative_to(run.request.workspace, reported);
      if (!contains(agent.files, file)) agent.files.push_back(file);
      if (agent.task.access != Access::write) continue;
      if (several) {
        if (folder_path(run.request.folders, file) &&
            scopes_overlap(run.request.folders, {file}, agent.task.paths)) {
          continue;
        }
      } else {
        const std::optional<std::string> path = normalize_path(file);
        if (path && paths_overlap({*path}, agent.task.paths)) continue;
      }
      notice(agent, "Changed " + file + ", which is outside its paths: " +
                        (agent.task.paths.empty() ? "the workspace" : joined(agent.task.paths)));
    }
  }

  // The result of a turn in which the agent worked on its own task.
  void on_report(Agent& agent, const Report& report) {
    agent.report = report.report;
    record_files(agent, report);
    const bool waits = report.status == ReportStatus::waiting;
    for (const OutMessage& message : report.messages) {
      if (!waits || message.kind != MessageKind::question) route(agent.task.id, message);
    }

    switch (report.status) {
      case ReportStatus::failed:
        return fail(agent, blank(report.summary) ? "The agent gave no reason" : report.summary);
      case ReportStatus::waiting: return on_questions(agent, report);
      case ReportStatus::done:
        if (!agent.task.reviews.empty() && has_blocker(report)) return on_blockers(agent, report);
        return complete(agent, report.summary);
    }
  }

  void on_questions(Agent& agent, const Report& report) {
    const int over = ++agent.waits - run.limits.max_questions;
    for (const OutMessage& message : report.messages) {
      if (message.kind == MessageKind::question) ask(agent, message, over > 0);
    }
    if (over > 1) return fail(agent, kQuestionLimit);
    set_status(agent, TaskStatus::waiting, report.summary);
  }

  void on_blockers(Agent& reviewer, const Report& report) {
    if (++reviewer.reviews >= run.limits.max_reviews) {
      return fail(reviewer,
                  "Blockers remain after " + std::to_string(reviewer.reviews) + " reviews");
    }
    const std::vector<std::string>& authors = reviewer.task.reviews;
    reviewer.fixers.clear();
    std::string lost;  // an author that cannot fix anything any more
    for (const std::string& id : authors) {
      std::vector<std::string> blockers;
      for (const Finding& finding : report.findings) {
        if (!finding.blocker) continue;
        const bool stray = !contains(authors, finding.task);
        if (id != (stray ? authors.front() : finding.task)) continue;
        const bool named = stray && !finding.task.empty();
        blockers.push_back((named ? "About " + finding.task + ": " : "") + finding.body);
      }
      if (blockers.empty()) continue;
      const std::string body = blockers.size() == 1 ? blockers.front() : bullets(blockers);
      const std::string message = send(reviewer.task.id, id, MessageKind::findings, body);
      Agent& author = *find(id);
      if (ended_badly(author.status)) {
        drop(message, kFinished);
        lost = id;
        continue;
      }
      reviewer.fixers.push_back(id);
      author.fixes.push_back({message, reviewer.task.id, MessageKind::findings, body, {}, false});
      if (author.status == TaskStatus::done) set_status(author, TaskStatus::running);
    }
    if (!lost.empty()) return fail(reviewer, "Fix of " + lost + " failed");
    set_status(reviewer, TaskStatus::waiting, report.summary);
  }

  // ---- The whole run

  bool start(const RunRequest& request, const std::vector<ProviderStatus>& providers,
             const Limits& limits, std::string& error) {
    if (run.active) {
      error = "A run is already active";
      return false;
    }
    if (blank(request.prompt)) {
      error = "The prompt is empty";
      return false;
    }
    const auto picked = std::ranges::find(providers, request.lead_provider, &ProviderStatus::id);
    const bool moved = picked == providers.end() || !picked->available;
    std::string lead = request.lead_provider;
    if (moved) {
      auto candidates = fallback_providers(providers, {}, lead, true);
      if (candidates.empty()) {
        error = no_lead_text(providers, {});
        return false;
      }
      lead = std::move(candidates.front());
    }
    error.clear();

    ++run_counter;
    run = Run();
    run.active = true;
    run.request = request;
    run.providers = providers;
    run.limits = limits;
    Agent& agent = run.agents.emplace_back();
    agent.task.id = "lead";
    agent.task.title = "Lead";
    agent.task.role = "lead";
    agent.provider = std::move(lead);
    if (!moved) agent.session = request.lead_session;
    agent.again.emplace();
    agent.again->purpose = agent.again->task = TurnPurpose::plan;

    Event started = event_of(EventKind::run_started);
    started.text = request.prompt;
    started.ref = path_to_utf8(request.workspace);
    started.provider = agent.provider;
    started.parent = request.parent;
    started.models = request.models;
    started.folders = request.folders;
    started.workspace_file = request.workspace_file;
    if (deps.redact) {
      for (auto& [id, model] : started.models) {
        model.model = deps.redact(model.model);
        model.effort = deps.redact(model.effort);
      }
    }
    emit(std::move(started));
    if (!request.replay_notice.empty()) chat_notice(request.replay_notice);
    if (moved && !request.lead_provider.empty()) {
      notice(agent, moved_text(request.lead_provider, agent.provider, kNotAvailable));
    }
    if (!agent.session.empty()) {
      // Told at once, so that a first turn that dies early does not lose the conversation.
      Event session = event_of(EventKind::session, agent.task.id);
      session.ref = agent.session;
      emit(std::move(session));
    }
    emit_status(RunStatus::planning);
    advance();
    return true;
  }

  void cancel() {
    if (!run.active || run.ended || run.cancelling) return;
    run.cancelling = true;
    for (auto& record : run.prompts) {
      if (record.prompt.kind == PromptKind::question && record.prompt.state == PromptState::pending)
        change_prompt(record.prompt, PromptState::cancelled);
    }
    for (Agent& agent : run.agents) {
      if (!has_ended(agent.status)) end(agent, TaskStatus::cancelled, {});
      drop_all(agent.to_answer);
      drop_all(agent.fixes);
    }
    cancel_turns();
  }

  void cancel_turns() {
    for (const Agent& agent : run.agents) {
      if (agent.active) deps.runner->cancel(agent.active->id);
    }
  }
};

Engine::Engine(EngineDeps deps) : impl_(std::make_unique<Impl>()) {
  impl_->deps = std::move(deps);
}

Engine::~Engine() {
  if (!impl_->run.cancelling) impl_->cancel_turns();
}

bool Engine::start(const RunRequest& request, const std::vector<ProviderStatus>& providers,
                   const Limits& limits, std::string& error) {
  return impl_->start(request, providers, limits, error);
}

void Engine::cancel() { impl_->cancel(); }

bool Engine::steer(std::string_view text, std::string& id, std::string& error) {
  return impl_->steer(text, id, error);
}

bool Engine::respond_to_prompt(std::string_view id, PromptAction action, std::string_view answer,
                               std::string& error) {
  return impl_->respond_to_prompt(id, action, answer, error);
}

std::vector<Event> Engine::pump() {
  Run& run = impl_->run;
  if (!run.active) return {};
  for (TurnEvent& event : impl_->deps.runner->poll()) impl_->on_turn_event(event);
  impl_->expire_questions();
  impl_->advance();
  impl_->offer_steering();
  if (run.ended) run.active = false;
  return std::exchange(run.events, {});
}

bool Engine::active() const { return impl_->run.active; }

}  // namespace nexus
