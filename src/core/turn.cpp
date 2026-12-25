#include <nexus/turn.h>

#include <algorithm>
#include <iterator>
#include <nlohmann/json.hpp>
#include <utility>

#include "turn_schema.h"

namespace nexus {

const std::string& turn_schema(TurnPurpose task, bool lead) {
  using nlohmann::json;
  const auto with_steering = [](const std::string& schema) {
    json doc = json::parse(schema);
    const json string = {{"type", "string"}};
    const json body = {{"type", "string"}, {"minLength", 1}};
    const auto object = [](json fields, json required) {
      return json{{"type", "object"}, {"properties", fields}, {"required", required},
                  {"additionalProperties", false}};
    };
    const auto array = [](json items) { return json{{"type", "array"}, {"items", items}}; };
    const json forward = array(object({{"to", string}, {"body", body}}, {"to", "body"}));
    doc["properties"]["steering"] =
        array(object({{"id", string}, {"ack", body}, {"forward", forward}}, {"id", "ack", "forward"}));
    doc["required"].push_back("steering");
    return doc.dump();
  };
  if (!lead) return task == TurnPurpose::plan ? plan_schema() : report_schema();
  static const std::string plan = with_steering(plan_schema());
  static const std::string report = with_steering(report_schema());
  return task == TurnPurpose::plan ? plan : report;
}

bool TurnRunner::respond_to_approval(std::uint64_t, std::string_view, ApprovalDecision) {
  return false;
}

SteerOffer TurnRunner::steer(std::uint64_t, std::string_view, std::string_view) {
  return SteerOffer::unsupported;
}

void TurnRunner::refresh_account(std::string_view) {}

std::vector<AccountTelemetry> TurnRunner::poll_account() { return {}; }


struct ScriptedRunner::Impl {
  struct Due {
    std::int64_t time_ms = 0;
    TurnEvent event;
  };
  struct Playing {
    std::uint64_t id = 0;
    std::vector<Due> steps;  // those not polled yet
  };

  Script script;
  std::function<std::int64_t()> now_ms;
  std::vector<Playing> turns;
};

ScriptedRunner::ScriptedRunner(Script script, std::function<std::int64_t()> now_ms)
    : impl_(std::make_unique<Impl>()) {
  impl_->script = std::move(script);
  impl_->now_ms = std::move(now_ms);
}
ScriptedRunner::~ScriptedRunner() = default;

void ScriptedRunner::start(std::uint64_t id, const TurnRequest& request) {
  Impl::Playing turn;
  turn.id = id;
  std::int64_t time = impl_->now_ms();
  for (ScriptStep& step : impl_->script(request)) {
    time += std::max(step.delay_ms, 0);
    step.event.turn = id;
    const bool last = step.event.kind == TurnEventKind::finished;
    turn.steps.push_back({time, std::move(step.event)});
    if (last) break;
  }
  impl_->turns.push_back(std::move(turn));
}

void ScriptedRunner::cancel(std::uint64_t id) {
  for (Impl::Playing& turn : impl_->turns) {
    if (turn.id != id) continue;
    TurnEvent end;
    end.turn = id;
    end.kind = TurnEventKind::finished;
    end.outcome = TurnOutcome::cancelled;
    end.text = "Cancelled";
    turn.steps.clear();
    turn.steps.push_back({impl_->now_ms(), std::move(end)});
  }
}

std::vector<TurnEvent> ScriptedRunner::poll() {
  const std::int64_t now = impl_->now_ms();
  std::vector<Impl::Due> due;
  for (Impl::Playing& turn : impl_->turns) {
    const auto later = std::find_if(turn.steps.begin(), turn.steps.end(),
                                    [&](const Impl::Due& step) { return step.time_ms > now; });
    std::move(turn.steps.begin(), later, std::back_inserter(due));
    turn.steps.erase(turn.steps.begin(), later);
  }
  // Turns that ran at the same time are told in the order things happened.
  std::stable_sort(due.begin(), due.end(), [](const Impl::Due& a, const Impl::Due& b) {
    return a.time_ms < b.time_ms;
  });

  std::vector<TurnEvent> events;
  for (Impl::Due& step : due) {
    if (step.event.kind == TurnEventKind::finished) {
      std::erase_if(impl_->turns,
                    [&](const Impl::Playing& turn) { return turn.id == step.event.turn; });
    }
    events.push_back(std::move(step.event));
  }
  return events;
}

}  // namespace nexus
