#include <nexus/plan.h>

#include <algorithm>
#include <cstddef>
#include <deque>
#include <initializer_list>
#include <nlohmann/json.hpp>
#include <utility>

#include "text_util.h"

namespace nexus {
namespace {

using nlohmann::json;
using nlohmann::ordered_json;
using Strings = std::vector<std::string>;

bool contains(const Strings& items, const std::string& item) {
  return std::find(items.begin(), items.end(), item) != items.end();
}

void add_once(Strings& items, const std::string& item) {
  if (!contains(items, item)) items.push_back(item);
}

bool control_character(unsigned char ch) { return ch < 0x20 || ch == 0x7f; }

void append_errors(Strings& errors, Strings& found) {
  constexpr std::size_t limit = 20;
  for (std::size_t i = 0; i < std::min(found.size(), limit); ++i) {
    std::replace_if(found[i].begin(), found[i].end(), control_character, '?');
    errors.push_back(std::move(found[i]));
  }
  if (found.size() > limit) errors.push_back("and " + std::to_string(found.size() - limit) + " more");
}

// ---- Schemas ---------------------------------------------------------------------

ordered_json string_type() { return {{"type", "string"}}; }

ordered_json enum_type(const Strings& values) { return {{"type", "string"}, {"enum", values}}; }

ordered_json list_type(ordered_json items) {
  return {{"type", "array"}, {"items", std::move(items)}};
}

// A closed object that requires all its keys.
ordered_json object_type(std::initializer_list<std::pair<const char*, ordered_json>> fields) {
  ordered_json properties = ordered_json::object();
  ordered_json required = ordered_json::array();
  for (const auto& [key, type] : fields) {
    properties[key] = type;
    required.push_back(key);
  }
  return {{"type", "object"},
          {"properties", std::move(properties)},
          {"required", std::move(required)},
          {"additionalProperties", false}};
}

// ---- Reading ---------------------------------------------------------------------

// The text of the last fenced json block. A fence can only be at the start or the end
// of a line: inside JSON, a line cannot end or start with one.
std::optional<std::string_view> last_json_fence(std::string_view text) {
  constexpr std::string_view fence = "```";
  std::optional<std::string_view> found;
  std::optional<std::size_t> open;
  for (std::size_t begin = 0; begin < text.size();) {
    const std::size_t newline = text.find('\n', begin);
    const std::size_t next = newline == std::string_view::npos ? text.size() : newline + 1;
    const std::string_view line = trim(text.substr(begin, next - begin));
    const std::size_t mark = line.starts_with(fence) ? 0 : line.rfind(fence);
    const std::string_view tag = mark == std::string_view::npos
                                     ? std::string_view{}
                                     : trim(line.substr(mark + fence.size()));
    const bool json_tag = equal_ignoring_case(tag.substr(0, 4), "json");
    const bool has_attributes = mark == 0 && tag.size() > 4 && tag[4] == ' ' &&
                                tag.find('`') == std::string_view::npos;
    if (json_tag && (tag.size() == 4 || has_attributes)) {
      open = next;
    } else if (open && (line.starts_with(fence) || line.ends_with(fence))) {
      const std::size_t close = begin + text.substr(begin, next - begin).rfind(fence);
      found = text.substr(*open, line.starts_with(fence) ? begin - *open : close - *open);
      open.reset();
    }
    begin = next;
  }
  if (open) found = text.substr(*open);   // the end was forgotten
  return found;
}

json parse_json(std::string_view text) { return json::parse(text, nullptr, false); }

// Discarded if the text holds no JSON.
json find_json(std::string_view text) {
  text = trim(text);
  json found = parse_json(text);
  if (!found.is_discarded()) return found;
  if (const auto block = last_json_fence(text)) {
    found = parse_json(*block);
    if (!found.is_discarded()) return found;
  }
  const std::size_t first = text.find('{');
  const std::size_t last = text.rfind('}');
  if (first == std::string_view::npos || last == std::string_view::npos || last < first) {
    return json(json::value_t::discarded);
  }
  return parse_json(text.substr(first, last - first + 1));
}

void read_user_question(const json& doc, std::string& question, Strings& errors) {
  const auto field = doc.find("user_question");
  if (field == doc.end()) return;
  if (field->is_string()) {
    const auto& text = field->get_ref<const std::string&>();
    if (text.empty()) return;
    if (text.size() <= 4096 && !trim(text).empty() &&
        std::ranges::none_of(text, [](unsigned char ch) {
          return ch < 0x20 && ch != '\t' && ch != '\r' && ch != '\n';
        })) {
      question = trim(text);
      return;
    }
  }
  errors.push_back("invalid user_question");
}

enum class Need { optional, required };

// Reads the fields of one object. What is wrong becomes a line in errors.
class Fields {
 public:
  Fields(const json& object, std::string prefix, Strings& errors)
      : object_(object), prefix_(std::move(prefix)), errors_(errors) {}

  void text(const char* key, std::string& out, Need need = Need::optional) {
    const json* value = find(key, need);
    if (!value) return;
    if (!value->is_string()) return wrong(key);
    out = value->get<std::string>();
  }

  void list(const char* key, Strings& out) {
    const json* value = find(key, Need::optional);
    if (!value) return;
    if (!value->is_array() || !std::all_of(value->begin(), value->end(),
                                           [](const json& item) { return item.is_string(); })) {
      return wrong(key);
    }
    for (const json& item : *value) out.push_back(item.get<std::string>());
  }

  template <class T>
  void choice(const char* key, T& out,
              std::initializer_list<std::pair<std::string_view, T>> values,
              Need need = Need::optional) {
    const json* value = find(key, need);
    if (!value) return;
    if (value->is_string()) {
      for (const auto& [name, choice] : values) {
        if (value->get_ref<const std::string&>() == name) {
          out = choice;
          return;
        }
      }
    }
    wrong(key);
  }

  // Calls read(Fields&) for each object of a list.
  template <class Read>
  void objects(const char* key, Read read) {
    const json* value = find(key, Need::optional);
    if (!value) return;
    if (!value->is_array()) return wrong(key);
    for (std::size_t i = 0; i < value->size(); ++i) {
      const std::string place = prefix_ + key + "[" + std::to_string(i) + "]";
      if (!(*value)[i].is_object()) {
        errors_.push_back("wrong type: " + place);
        continue;
      }
      Fields item((*value)[i], place + ".", errors_);
      read(item);
    }
  }

 private:
  const json* find(const char* key, Need need) {
    const auto it = object_.find(key);
    if (it != object_.end()) return &*it;
    if (need == Need::required) errors_.push_back("missing field: " + prefix_ + key);
    return nullptr;
  }
  void wrong(const char* key) { errors_.push_back("wrong type: " + prefix_ + key); }

  const json& object_;
  std::string prefix_;
  Strings& errors_;
};

// ---- Checks ----------------------------------------------------------------------

bool valid_id(std::string_view id) {
  const auto letter_or_digit = [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
  };
  return !id.empty() && id.size() <= 32 && id != "lead" && letter_or_digit(id[0]) &&
         std::all_of(id.begin(), id.end(),
                     [&](char c) { return letter_or_digit(c) || c == '_' || c == '-'; });
}

Strings without_duplicates(const Strings& items) {
  Strings out;
  for (const auto& item : items) add_once(out, item);
  return out;
}

// Checks the task at `index` and corrects what is corrected silently.
void check_task(Plan& plan, std::size_t index, const PlanRules& rules, Strings& errors) {
  PlanTask& task = plan.tasks[index];
  const auto fail = [&](const std::string& what) {
    errors.push_back("task " + task.id + ": " + what);
  };
  const auto has_id = [](const std::string& id) {
    return [&id](const PlanTask& other) { return other.id == id; };
  };
  const auto known = [&](const std::string& id) {
    return std::any_of(plan.tasks.begin(), plan.tasks.end(), has_id(id));
  };
  task.depends_on = without_duplicates(task.depends_on);
  task.reviews = without_duplicates(task.reviews);

  if (!valid_id(task.id)) fail("invalid id");
  const auto here = plan.tasks.begin() + static_cast<std::ptrdiff_t>(index);
  if (std::any_of(plan.tasks.begin(), here, has_id(task.id))) fail("duplicate id");
  if (!contains(plan_roles(), task.role)) fail("unknown role \"" + task.role + "\"");
  if (!task.provider.empty() && !contains(rules.providers, task.provider)) {
    fail("unknown provider \"" + task.provider + "\"");
  }
  if (trim(task.instructions).empty()) fail("empty instructions");
  for (const auto& id : task.depends_on) {
    if (!known(id)) fail("unknown dependency \"" + id + "\"");
  }
  for (const auto& id : task.reviews) {
    if (!known(id)) fail("unknown review target \"" + id + "\"");
  }
  if (!task.reviews.empty() && task.role != "reviewer") fail("only a reviewer can review");

  Strings paths;
  bool whole_workspace = false;
  for (const auto& path : task.paths) {
    if (const auto normal = normalize_path(path)) {
      if (normal->empty()) {
        whole_workspace = true;
      } else if (!rules.folders.empty()) {
        const std::size_t slash = normal->find('/');
        const std::string_view first = slash == std::string_view::npos
                                           ? std::string_view(*normal)
                                           : std::string_view(*normal).substr(0, slash);
        const auto match = std::find_if(rules.folders.begin(), rules.folders.end(),
                                        [&](const std::string& name) {
                                          return equal_ignoring_case(name, first);
                                        });
        if (match == rules.folders.end()) {
          std::string names;
          for (std::size_t i = 0; i < rules.folders.size(); ++i) {
            if (i > 0) names += ", ";
            names += rules.folders[i];
          }
          fail("path \"" + path + "\" must start with the name of a workspace folder: " + names);
        } else {
          std::string canonical = *match;
          if (slash != std::string_view::npos) canonical += normal->substr(slash);
          add_once(paths, canonical);
        }
      } else {
        add_once(paths, *normal);
      }
    } else {
      fail("invalid path \"" + path + "\"");
    }
  }
  task.paths = whole_workspace ? Strings() : std::move(paths);

  if (!task.reviews.empty()) task.access = Access::read;
  for (const auto& id : task.reviews) add_once(task.depends_on, id);
}

// The shortest way from the task at `start` through dependencies back to itself, or "".
// All dependencies must be known.
std::string cycle_through(const Plan& plan, std::size_t start) {
  const std::size_t none = plan.tasks.size();
  const auto index_of = [&](const std::string& id) {
    std::size_t i = 0;
    while (plan.tasks[i].id != id) ++i;
    return i;
  };
  std::vector<std::size_t> came_from(plan.tasks.size(), none);
  std::deque<std::size_t> queue{start};
  while (!queue.empty()) {
    const std::size_t at = queue.front();
    queue.pop_front();
    for (const auto& id : plan.tasks[at].depends_on) {
      const std::size_t next = index_of(id);
      if (next == start) {
        std::string way = plan.tasks[start].id;
        for (std::size_t i = at; i != start; i = came_from[i]) {
          way = plan.tasks[i].id + " -> " + way;
        }
        return plan.tasks[start].id + " -> " + way;
      }
      if (came_from[next] != none) continue;
      came_from[next] = at;
      queue.push_back(next);
    }
  }
  return {};
}

void check_cycle(const Plan& plan, Strings& errors) {
  // The first task that is on a cycle is also the first one of that cycle.
  for (std::size_t i = 0; i < plan.tasks.size(); ++i) {
    const std::string way = cycle_through(plan, i);
    if (way.empty()) continue;
    errors.push_back("dependency cycle: " + way);
    return;
  }
}

Strings split_path(std::string_view path) {
  Strings parts;
  while (!path.empty()) {
    const std::size_t slash = path.find('/');
    if (slash != 0) parts.emplace_back(path.substr(0, slash));
    if (slash == std::string_view::npos) break;
    path.remove_prefix(slash + 1);
  }
  return parts;
}

}  // namespace

bool contains_user_question(std::string_view text) {
  const json doc = find_json(text);
  if (!doc.is_object()) return false;
  const auto question = doc.find("user_question");
  return question != doc.end() && (!question->is_string() || !question->get_ref<const std::string&>().empty());
}

const std::string& plan_schema() {
  static const std::string text =
      object_type({{"reply", string_type()},
                   {"user_question", string_type()},
                   {"tasks", list_type(object_type({{"id", string_type()},
                                                    {"title", string_type()},
                                                    {"role", enum_type(plan_roles())},
                                                    {"provider", string_type()},
                                                    {"depends_on", list_type(string_type())},
                                                    {"access", enum_type({"read", "write"})},
                                                    {"paths", list_type(string_type())},
                                                    {"reviews", list_type(string_type())},
                                                    {"instructions", string_type()}}))}})
          .dump();
  return text;
}

const std::string& report_schema() {
  static const std::string text =
      object_type(
          {{"status", enum_type({"done", "waiting", "failed"})},
           {"summary", string_type()},
           {"report", string_type()},
           {"user_question", string_type()},
           {"files_changed", list_type(string_type())},
           {"messages", list_type(object_type({{"to", string_type()},
                                               {"kind", enum_type({"info", "question", "answer"})},
                                               {"body", string_type()}}))},
           {"verdict", enum_type({"none", "approved", "changes_requested"})},
           {"findings", list_type(object_type({{"task", string_type()},
                                               {"severity", enum_type({"blocker", "note"})},
                                               {"body", string_type()}}))}})
          .dump();
  return text;
}

std::optional<Plan> parse_plan(std::string_view text, const PlanRules& rules,
                               std::vector<std::string>& errors) {
  const json doc = find_json(text);
  if (!doc.is_object()) {
    errors.push_back("not valid JSON");
    return std::nullopt;
  }
  Strings found;
  const auto refuse = [&]() -> std::optional<Plan> {
    append_errors(errors, found);
    return std::nullopt;
  };

  Plan plan;
  Fields fields(doc, "", found);
  fields.text("reply", plan.reply);
  read_user_question(doc, plan.user_question, found);
  fields.objects("tasks", [&](Fields& item) {
    PlanTask task;
    item.text("id", task.id, Need::required);
    item.text("title", task.title, Need::required);
    item.text("role", task.role, Need::required);
    item.text("provider", task.provider);
    item.list("depends_on", task.depends_on);
    item.choice<Access>("access", task.access, {{"read", Access::read}, {"write", Access::write}});
    item.list("paths", task.paths);
    item.list("reviews", task.reviews);
    item.text("instructions", task.instructions, Need::required);
    plan.tasks.push_back(std::move(task));
  });
  if (!plan.user_question.empty() && (!plan.tasks.empty() || !trim(plan.reply).empty())) {
    found.push_back("invalid user_question combination");
  }
  if (found.empty() && plan.user_question.empty() && plan.tasks.empty() && trim(plan.reply).empty()) {
    found.push_back("missing field: tasks");
  }
  if (!found.empty()) return refuse();

  if (std::cmp_greater(plan.tasks.size(), rules.max_tasks)) {
    found.push_back("too many tasks: " + std::to_string(plan.tasks.size()) + ", at most " +
                    std::to_string(rules.max_tasks));
  }
  for (std::size_t i = 0; i < plan.tasks.size(); ++i) check_task(plan, i, rules, found);
  if (found.empty()) check_cycle(plan, found);
  if (!found.empty()) return refuse();
  return plan;
}

std::optional<Report> parse_report(std::string_view text, std::vector<std::string>& errors) {
  const json doc = find_json(text);
  if (!doc.is_object()) {
    errors.push_back("not valid JSON");
    return std::nullopt;
  }
  Strings found;
  Report report;
  Fields fields(doc, "", found);
  fields.choice<ReportStatus>("status", report.status,
                              {{"done", ReportStatus::done},
                               {"waiting", ReportStatus::waiting},
                               {"failed", ReportStatus::failed}},
                              Need::required);
  fields.text("summary", report.summary);
  fields.text("report", report.report);
  read_user_question(doc, report.user_question, found);
  fields.list("files_changed", report.files_changed);
  fields.objects("messages", [&](Fields& item) {
    OutMessage message;
    item.text("to", message.to, Need::required);
    item.choice<MessageKind>("kind", message.kind,
                             {{"info", MessageKind::info},
                              {"question", MessageKind::question},
                              {"answer", MessageKind::answer}});
    item.text("body", message.body, Need::required);
    report.messages.push_back(std::move(message));
  });
  fields.choice<Verdict>("verdict", report.verdict,
                         {{"none", Verdict::none},
                          {"approved", Verdict::approved},
                          {"changes_requested", Verdict::changes_requested}});
  fields.objects("findings", [&](Fields& item) {
    Finding finding;
    // A review must not pass because the model left this key out.
    finding.blocker = report.verdict == Verdict::changes_requested;
    item.text("task", finding.task);
    item.choice<bool>("severity", finding.blocker, {{"blocker", true}, {"note", false}});
    item.text("body", finding.body, Need::required);
    report.findings.push_back(std::move(finding));
  });
  if (!report.user_question.empty() &&
      (report.status != ReportStatus::waiting ||
       std::ranges::any_of(report.messages, [](const OutMessage& message) {
         return message.kind == MessageKind::question;
       }))) {
    found.push_back("invalid user_question combination");
  }
  if (found.empty() && report.user_question.empty() && report.status == ReportStatus::waiting &&
      std::none_of(report.messages.begin(), report.messages.end(), [](const OutMessage& message) {
        return message.kind == MessageKind::question;
      })) {
    found.push_back("waiting needs a question");
  }
  if (found.empty()) return report;
  append_errors(errors, found);
  return std::nullopt;
}

const std::vector<std::string>& plan_roles() {
  static const Strings roles = {
      "designer",               "test-writer",         "reviewer",
      "agent-implementer",      "ai-implementer",      "backend-implementer",
      "frontend-implementer",   "web-server-implementer", "web-ui-implementer",
      "general",                "blender-designer",    "blender-implementer"};
  return roles;
}

std::optional<std::string> normalize_path(std::string_view text) {
  if (text.find_first_of(":*?<>|\"") != std::string_view::npos ||
      std::any_of(text.begin(), text.end(), control_character)) return std::nullopt;
  std::string path(text);
  std::replace(path.begin(), path.end(), '\\', '/');
  if (path.starts_with('/')) return std::nullopt;
  std::string out;
  for (const auto& part : split_path(path)) {
    if (part == ".") continue;
    if (part.front() == ' ' || part.back() == ' ' || part.back() == '.') return std::nullopt;
    if (!out.empty()) out += '/';
    out += part;
  }
  return out;
}

bool paths_overlap(const std::vector<std::string>& a, const std::vector<std::string>& b) {
  if (a.empty() || b.empty()) return true;
  for (const auto& x : a) {
    const Strings left = split_path(x);
    for (const auto& y : b) {
      const Strings right = split_path(y);
      const std::size_t shared = std::min(left.size(), right.size());
      if (std::equal(left.begin(), left.begin() + static_cast<std::ptrdiff_t>(shared),
                     right.begin(), equal_ignoring_case)) {
        return true;
      }
    }
  }
  return false;
}

}  // namespace nexus
