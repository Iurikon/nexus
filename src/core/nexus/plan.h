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
  std::string user_question;
};
struct PlanRules {
  std::vector<std::string> providers;      // known ids, available or not
  int max_tasks = 8;
  std::vector<std::string> folders;        // names, or empty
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
  std::string user_question;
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
