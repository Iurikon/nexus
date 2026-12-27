#include <nexus/scores.h>

#include <algorithm>
#include <fstream>
#include <limits>
#include <set>

#include <nlohmann/json.hpp>

#include <nexus/config.h>
#include <nexus/events.h>
#include "platform.h"
#include "replace_file.h"

namespace nexus {
namespace {
using nlohmann::json;
namespace fs = std::filesystem;
constexpr auto kUnreadable = "The scores could not be read. A new file starts with the next round.";

bool review_clear(const RunState& run, const PlanTask& review, std::string_view task) {
  const auto* reviewer = run.agent(review.id);
  if (!reviewer) return false;
  if (reviewer->status == TaskStatus::done) return true;
  const auto report = std::find_if(reviewer->reports.rbegin(), reviewer->reports.rend(),
                                   [](const AgentReport& entry) {
                                     return entry.report.status == ReportStatus::done;
                                   });
  return report != reviewer->reports.rend() &&
         std::ranges::none_of(report->report.findings, [&](const Finding& finding) {
           const bool stray = std::ranges::find(review.reviews, finding.task) == review.reviews.end();
           return finding.blocker && task == (stray ? review.reviews.front() : finding.task);
         });
}

int tie_order(std::string_view provider) {
  if (provider == "claude") return 0;
  if (provider == "codex") return 1;
  if (provider == "gemini") return 2;
  if (provider == "deepseek") return 4;
  return 3;
}

bool nonnegative(const json& value, std::int64_t max) {
  if (value.is_number_unsigned()) return value.get<std::uint64_t>() <= static_cast<std::uint64_t>(max);
  return value.is_number_integer() && value.get<std::int64_t>() >= 0 &&
         value.get<std::int64_t>() <= max;
}

std::optional<Scores> decode_scores(const json& doc) {
  if (!doc.is_object() || !doc.contains("schema") || !nonnegative(doc["schema"], 1) ||
      doc["schema"] != 1 || !doc.contains("lead") || !doc["lead"].is_string() ||
      !doc.contains("rounds") || !doc["rounds"].is_array()) return std::nullopt;
  Scores scores{doc["lead"].get<std::string>(), {}};
  std::set<std::string> seen;
  for (const auto& entry : doc["rounds"]) {
    if (!entry.is_object() || !entry.contains("run") || !entry["run"].is_string() ||
        !entry.contains("ended_ms") || !nonnegative(entry["ended_ms"], std::numeric_limits<std::int64_t>::max()) ||
        !entry.contains("points") || !entry["points"].is_object()) return std::nullopt;
    ScoreRound round{entry["run"].get<std::string>(), entry["ended_ms"].get<std::int64_t>(), {}};
    if (round.run.empty() || !seen.insert(round.run).second) return std::nullopt;
    for (const auto& [provider, value] : entry["points"].items()) {
      if (provider.empty() || !nonnegative(value, std::numeric_limits<int>::max()) || value == 0)
        return std::nullopt;
      round.points.emplace(provider, value.get<int>());
    }
    scores.rounds.push_back(std::move(round));
  }
  return scores;
}
}  // namespace

std::optional<std::map<std::string, int>> round_points(const RunState& run) {
  std::optional<std::map<std::string, int>> points;
  for (const auto& task : run.plan.tasks) {
    if (!task.role.ends_with("-implementer")) continue;
    if (!points) points.emplace();
    const auto* agent = run.agent(task.id);
    if (!agent || agent->status != TaskStatus::done || agent->provider.empty()) continue;
    const bool clear = std::ranges::all_of(run.plan.tasks, [&](const PlanTask& review) {
      return std::ranges::find(review.reviews, task.id) == review.reviews.end() ||
             review_clear(run, review, task.id);
    });
    if (clear) ++(*points)[agent->provider];
  }
  return points;
}

bool add_round(Scores& scores, ScoreRound round, const Config& config, std::string_view current_lead) {
  if (std::ranges::find(scores.rounds, round.run, &ScoreRound::run) != scores.rounds.end()) return false;
  const auto pos = std::ranges::upper_bound(scores.rounds, round.ended_ms, {}, &ScoreRound::ended_ms);
  scores.rounds.insert(pos, std::move(round));
  scores.lead = score_leader(scores, config, current_lead);
  return true;
}

std::vector<ScoreRow> score_rows(const Scores& scores, const Config& config) {
  std::map<std::string, int> totals;
  for (const auto& round : scores.rounds) {
    for (const auto& [provider, points] : round.points) {
      auto& total = totals[provider];
      total += std::min(points, std::numeric_limits<int>::max() - total);
    }
  }
  std::vector<ScoreRow> rows;
  const auto add = [&](const std::string& id, int total) {
    int last = 0;
    if (!scores.rounds.empty()) {
      const auto& points = scores.rounds.back().points;
      const auto found = points.find(id);
      if (found != points.end()) last = found->second;
    }
    rows.push_back({0, id, total, last});
  };
  for (const auto& provider : config.providers) {
    const auto found = totals.find(provider.id);
    if (provider.enabled || found != totals.end())
      add(provider.id, found == totals.end() ? 0 : found->second);
    if (found != totals.end()) totals.erase(found);
  }
  for (const auto& [id, total] : totals) add(id, total);
  std::stable_sort(rows.begin(), rows.end(), [](const ScoreRow& a, const ScoreRow& b) {
    if (a.points != b.points) return a.points > b.points;
    return tie_order(a.provider) < tie_order(b.provider);
  });
  for (std::size_t i = 0; i < rows.size(); ++i)
    rows[i].rank = i && rows[i].points == rows[i - 1].points ? rows[i - 1].rank : static_cast<int>(i + 1);
  return rows;
}

std::string score_leader(const Scores& scores, const Config& config, std::string_view current_lead) {
  std::string best;
  int points = -1;
  for (const auto& row : score_rows(scores, config)) {
    if (row.points < points) break;
    const auto provider = std::ranges::find(config.providers, row.provider, &ProviderConfig::id);
    if (row.provider == "deepseek" || provider == config.providers.end() || !provider->enabled) continue;
    if (row.provider == current_lead) return row.provider;
    if (best.empty()) {
      best = row.provider;
      points = row.points;
    }
  }
  return best.empty() ? std::string(current_lead) : best;
}

Scores load_scores(const HostEnv& host, std::string& error) {
  error.clear();
  const auto path = data_dir(host) / "scores.json";
  std::error_code ec;
  if (!fs::exists(path, ec) && !ec) return {};
  std::ifstream in(path, std::ios::binary);
  if (in) {
    if (auto scores = decode_scores(json::parse(in, nullptr, false))) return std::move(*scores);
  }
  error = kUnreadable;
  return {};
}

bool save_scores(const HostEnv& host, const Scores& scores, std::string& error) {
  error.clear();
  const auto folder = data_dir(host);
  const auto path = folder / "scores.json";
  const auto fail = [&](const std::string& reason) {
    error = "The scores are not saved: " + reason;
    return false;
  };
  std::error_code ec;
  if (!make_private_folder(folder)) return fail("cannot create the folder " + path_to_utf8(folder));
  std::string read_error;
  load_scores(host, read_error);
  if (!read_error.empty()) {
    if (!fs::is_regular_file(path, ec)) return fail("cannot read the scores file");
    fs::rename(path, folder / "scores.json.bad", ec);
    if (ec) return fail(ec.message());
  }

  json rounds = json::array();
  for (const auto& round : scores.rounds)
    rounds.push_back({{"run", round.run}, {"ended_ms", round.ended_ms}, {"points", round.points}});
  const json doc{{"schema", 1}, {"lead", scores.lead}, {"rounds", std::move(rounds)}};
  std::string detail;
  if (!replace_file(path, doc.dump(2, ' ', false, json::error_handler_t::replace), detail))
    return fail(detail);
  return true;
}
}  // namespace nexus
