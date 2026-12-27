#pragma once
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus {

struct Config;
struct HostEnv;
struct RunState;

struct ScoreRound {
  std::string run;
  std::int64_t ended_ms = 0;
  std::map<std::string, int> points;
  bool operator==(const ScoreRound&) const = default;
};

struct Scores {
  std::string lead;
  std::vector<ScoreRound> rounds;
};

struct ScoreRow {
  int rank = 0;
  std::string provider;
  int points = 0, last_round = 0;
};

std::optional<std::map<std::string, int>> round_points(const RunState&);
bool add_round(Scores&, ScoreRound, const Config&, std::string_view current_lead);
std::vector<ScoreRow> score_rows(const Scores&, const Config&);
std::string score_leader(const Scores&, const Config&, std::string_view current_lead);
Scores load_scores(const HostEnv&, std::string& error);
bool save_scores(const HostEnv&, const Scores&, std::string& error);

}  // namespace nexus
