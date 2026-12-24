// Codex App Server v2 fake and exec fallback fake for providers and engine tests.
//
//   fake_codex_server --version                    prints a codex-cli version
//   fake_codex_server app-server [--listen ...]    speaks newline-delimited JSON-RPC v2
//   fake_codex_server exec ...                     the old exec --json route
//
// The app-server route is disabled when NEXUS_FAKE_CODEX_APPSERVER_MODE=unsupported.
// Prompts may contain directive lines starting with "#fake ":
//   hold                complete only after a turn/steer arrives
//   steer accept|stale|disconnect   what turn/steer does (default accept)
//   approval            send an approval request and an unsupported request
//   deltas              emit item/agentMessage/delta "he", "llo", canonical "hello"
//   tokens A/B,C/D      emit thread/tokenUsage/updated totals in order
//   tokens-bad          emit a total with missing inputTokens and explicit outputTokens 0
//   answer <file>       final structured answer (JSON object text)
//   hang                wait until killed
//   interrupt           nothing special; turn/interrupt is always honoured
// Every request and response is appended to $NEXUS_FAKE_LOG/appserver-<pid>.jsonl.
#include "fake_util.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

std::string json_escape(std::string_view text) {
  std::string out = "\"";
  for (const unsigned char c : text) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char buffer[8];
          sprintf_s(buffer, "\\u%04x", static_cast<unsigned>(c));
          out += buffer;
        } else {
          out += static_cast<char>(c);
        }
    }
  }
  return out + "\"";
}

bool decode_json_string(std::string_view raw, std::string& out) {
  raw = [&] {
    while (!raw.empty() && (raw.front() == ' ' || raw.front() == '\t' || raw.front() == '\r' ||
                            raw.front() == '\n'))
      raw.remove_prefix(1);
    while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t' || raw.back() == '\r' ||
                            raw.back() == '\n'))
      raw.remove_suffix(1);
    return raw;
  }();
  if (raw.size() < 2 || raw.front() != '"' || raw.back() != '"') return false;
  out.clear();
  for (std::size_t i = 1; i + 1 < raw.size(); ++i) {
    char c = raw[i];
    if (c != '\\') {
      out += c;
      continue;
    }
    if (++i + 1 > raw.size() - 1) return false;
    c = raw[i];
    switch (c) {
      case '"': out += '"'; break;
      case '\\': out += '\\'; break;
      case '/': out += '/'; break;
      case 'b': out += '\b'; break;
      case 'f': out += '\f'; break;
      case 'n': out += '\n'; break;
      case 'r': out += '\r'; break;
      case 't': out += '\t'; break;
      case 'u': {
        if (i + 4 >= raw.size() - 1) return false;
        unsigned code = 0;
        for (int k = 0; k < 4; ++k) {
          const char h = raw[++i];
          code <<= 4;
          if (h >= '0' && h <= '9') code |= static_cast<unsigned>(h - '0');
          else if (h >= 'a' && h <= 'f') code |= static_cast<unsigned>(h - 'a' + 10);
          else if (h >= 'A' && h <= 'F') code |= static_cast<unsigned>(h - 'A' + 10);
          else return false;
        }
        if (code < 0x80) {
          out += static_cast<char>(code);
        } else if (code < 0x800) {
          out += static_cast<char>(0xC0 | (code >> 6));
          out += static_cast<char>(0x80 | (code & 0x3F));
        } else {
          out += static_cast<char>(0xE0 | (code >> 12));
          out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
          out += static_cast<char>(0x80 | (code & 0x3F));
        }
        break;
      }
      default: out += c; break;
    }
  }
  return true;
}

std::size_t skip_ws(const std::string& text, std::size_t i) {
  while (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == '\r' ||
                             text[i] == '\n'))
    ++i;
  return i;
}

std::size_t skip_string(const std::string& text, std::size_t i) {
  if (i >= text.size() || text[i] != '"') return i;
  ++i;
  while (i < text.size()) {
    if (text[i] == '\\') {
      i += 2;
      continue;
    }
    if (text[i] == '"') return i + 1;
    ++i;
  }
  return i;
}

std::size_t skip_value(const std::string& text, std::size_t i) {
  i = skip_ws(text, i);
  if (i >= text.size()) return i;
  const char c = text[i];
  if (c == '"') return skip_string(text, i);
  if (c == '{' || c == '[') {
    const char open = c, close = c == '{' ? '}' : ']';
    int depth = 0;
    while (i < text.size()) {
      if (text[i] == '"') {
        i = skip_string(text, i);
        continue;
      }
      if (text[i] == open) ++depth;
      else if (text[i] == close) {
        if (--depth == 0) return i + 1;
      }
      ++i;
    }
    return i;
  }
  while (i < text.size() && text[i] != ',' && text[i] != '}' && text[i] != ']' &&
         text[i] != ' ' && text[i] != '\t' && text[i] != '\r' && text[i] != '\n')
    ++i;
  return i;
}

// A raw value of a key of the top-level JSON object.
std::optional<std::string> top_field(const std::string& object, std::string_view key) {
  std::size_t i = skip_ws(object, 0);
  if (i >= object.size() || object[i] != '{') return std::nullopt;
  ++i;
  for (;;) {
    i = skip_ws(object, i);
    if (i >= object.size() || object[i] == '}') return std::nullopt;
    if (object[i] != '"') return std::nullopt;
    const std::size_t end = skip_string(object, i);
    if (end <= i + 1) return std::nullopt;
    std::string name;
    if (!decode_json_string(object.substr(i, end - i), name)) return std::nullopt;
    i = skip_ws(object, end);
    if (i >= object.size() || object[i] != ':') return std::nullopt;
    ++i;
    i = skip_ws(object, i);
    const std::size_t value_end = skip_value(object, i);
    if (name == key) return object.substr(i, value_end - i);
    i = skip_ws(object, value_end);
    if (i < object.size() && object[i] == ',') {
      ++i;
      continue;
    }
    return std::nullopt;
  }
}

std::optional<std::string> string_field(const std::string& object, std::string_view key) {
  const auto raw = top_field(object, key);
  if (!raw) return std::nullopt;
  std::string out;
  if (!decode_json_string(*raw, out)) return std::nullopt;
  return out;
}

// First key of that name at any depth, used for input[0].text and fields inside params.
std::optional<std::string> any_string_field(const std::string& text, std::string_view key) {
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] != '"') continue;
    const std::size_t end = skip_string(text, i);
    std::string name;
    if (!decode_json_string(text.substr(i, end - i), name) || name != key) {
      i = end - 1;
      continue;
    }
    std::size_t j = skip_ws(text, end);
    if (j >= text.size() || text[j] != ':') {
      i = end - 1;
      continue;
    }
    j = skip_ws(text, j + 1);
    if (j >= text.size() || text[j] != '"') {
      i = end - 1;
      continue;
    }
    const std::size_t value_end = skip_string(text, j);
    std::string out;
    if (decode_json_string(text.substr(j, value_end - j), out)) return out;
    i = end - 1;
  }
  return std::nullopt;
}

std::string trim(std::string text) {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\n' || text.front() == '\r' ||
                           text.front() == '\t'))
    text.erase(text.begin());
  while (!text.empty() && (text.back() == ' ' || text.back() == '\n' || text.back() == '\r' ||
                           text.back() == '\t'))
    text.pop_back();
  return text;
}

std::vector<std::vector<std::string>> directive_lines(const std::string& prompt) {
  std::vector<std::vector<std::string>> out;
  std::size_t start = 0;
  while (start <= prompt.size()) {
    const std::size_t end = prompt.find('\n', start);
    std::string line = prompt.substr(start, end == std::string::npos ? end : end - start);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.starts_with("#fake ")) {
      line.erase(0, 6);
      std::vector<std::string> words;
      std::size_t p = 0;
      while (p < line.size()) {
        while (p < line.size() && line[p] == ' ') ++p;
        if (p >= line.size()) break;
        const std::size_t q = line.find(' ', p);
        words.push_back(line.substr(p, q == std::string::npos ? q : q - p));
        if (q == std::string::npos) break;
        p = q + 1;
      }
      if (!words.empty()) out.push_back(std::move(words));
    }
    if (end == std::string::npos) break;
    start = end + 1;
  }
  return out;
}

struct TurnState {
  std::string id, thread, prompt, answer;
  std::string steer_mode = "accept";
  bool hold = false, deltas = false, approval = false, hang = false, tokens_bad = false;
  bool deltas_sent = false;
  std::vector<std::pair<std::string, std::string>> tokens;
  std::size_t token_index = 0;
  int approval_pending = 0;
  Clock::time_point next{};
  Clock::time_point next_token{};
  bool active = false;
};

struct Log {
  std::FILE* file = nullptr;
  explicit Log(const std::string& path) {
    if (!path.empty()) _wfopen_s(&file, fake::widen(path).c_str(), L"ab");
  }
  ~Log() {
    if (file) std::fclose(file);
  }
  void line(std::string_view dir, std::string_view raw) {
    if (!file) return;
    const std::string text = "{\"dir\":" + json_escape(dir) + ",\"msg\":" + std::string(raw) + "}\n";
    std::fwrite(text.data(), 1, text.size(), file);
    std::fflush(file);
  }
};

struct Server {
  Log log;
  std::mutex incoming_mutex;
  std::deque<std::string> incoming;
  std::atomic<bool> eof{false};
  std::string thread = "T";
  int next_turn = 7;
  std::optional<TurnState> turn;
  int server_request = 0;

  explicit Server(std::string log_path) : log(std::move(log_path)) {}

  void send(const std::string& raw) {
    log.line("out", raw);
    fake::out(raw + "\n");
  }

  void respond(const std::string& id, const std::string& result) {
    send("{\"id\":" + id + ",\"result\":" + result + "}");
  }

  void fail(const std::string& id, int code, const std::string& message) {
    send("{\"id\":" + id + ",\"error\":{\"code\":" + std::to_string(code) +
         ",\"message\":" + json_escape(message) + "}}");
  }

  void send_notification(const std::string& method, const std::string& params) {
    send("{\"method\":" + json_escape(method) + ",\"params\":" + params + "}");
  }

  std::string thread_result() const {
    return "{\"thread\":{\"id\":" + json_escape(thread) +
           ",\"cliVersion\":\"0.180.0\"},\"approvalPolicy\":\"never\","
           "\"approvalsReviewer\":\"user\",\"cwd\":\"C:/\",\"model\":\"fake\","
           "\"modelProvider\":\"fake\",\"sandbox\":{\"type\":\"readOnly\","
           "\"networkAccess\":false}}";
  }

  void emit_tokens(const TurnState& state, const std::string& in, const std::string& out) {
    const std::string total = in == "bad"
                                  ? "{\"outputTokens\":" + out +
                                        ",\"cachedInputTokens\":0,\"reasoningOutputTokens\":0,"
                                        "\"totalTokens\":" + out + "}"
                                  : "{\"inputTokens\":" + in + ",\"outputTokens\":" + out +
                                        ",\"cachedInputTokens\":0,\"reasoningOutputTokens\":0,"
                                        "\"totalTokens\":" + std::to_string(std::stoll(in) + std::stoll(out)) + "}";
    const std::string params =
        "{\"threadId\":" + json_escape(state.thread) + ",\"turnId\":" + json_escape(state.id) +
        ",\"tokenUsage\":{\"total\":" + total +
        ",\"last\":{\"inputTokens\":0,\"outputTokens\":0,\"cachedInputTokens\":0,"
        "\"reasoningOutputTokens\":0,\"totalTokens\":0}}}";
    send_notification("thread/tokenUsage/updated", params);
  }

  void complete_turn() {
    if (!turn || !turn->active) return;
    TurnState state = *turn;
    if (state.deltas && !state.deltas_sent) {
      const std::string base =
          "\"threadId\":" + json_escape(state.thread) + ",\"turnId\":" + json_escape(state.id);
      send_notification("item/agentMessage/delta",
                        "{" + base + ",\"itemId\":\"i1\",\"delta\":\"he\"}");
      send_notification("item/agentMessage/delta",
                        "{" + base + ",\"itemId\":\"i1\",\"delta\":\"llo\"}");
      send_notification("item/completed",
                        "{" + base + ",\"completedAtMs\":0,\"item\":{\"type\":\"agentMessage\","
                         "\"id\":\"i1\",\"text\":\"hello\"}}");
    }
    while (state.token_index < state.tokens.size()) {
      emit_tokens(state, state.tokens[state.token_index].first,
                  state.tokens[state.token_index].second);
      ++state.token_index;
    }
    if (state.tokens_bad) emit_tokens(state, "bad", "0");
    const std::string answer =
        state.answer.empty()
            ? "{\"status\":\"done\",\"summary\":\"fake summary\",\"report\":\"fake report\","
              "\"files_changed\":[],\"messages\":[],\"verdict\":\"none\",\"findings\":[]}"
            : state.answer;
    const std::string base =
        "\"threadId\":" + json_escape(state.thread) + ",\"turnId\":" + json_escape(state.id);
    send_notification("item/completed",
                      "{" + base + ",\"completedAtMs\":0,\"item\":{\"type\":\"agentMessage\","
                       "\"id\":\"i2\",\"text\":" + json_escape(answer) + "}}");
    send_notification("turn/completed",
                      "{\"threadId\":" + json_escape(state.thread) +
                          ",\"turn\":{\"id\":" + json_escape(state.id) +
                          ",\"status\":\"completed\",\"items\":[{\"type\":\"agentMessage\","
                          "\"id\":\"i2\",\"text\":" + json_escape(answer) + "}]}}");
    turn->active = false;
    turn.reset();
  }

  void start_turn(const std::string& id, const std::string& params) {
    TurnState state;
    state.id = std::to_string(next_turn++);
    state.thread = thread;
    state.prompt = any_string_field(params, "text").value_or("");
    for (const auto& words : directive_lines(state.prompt)) {
      const std::string& name = words[0];
      const std::string value = words.size() > 1 ? words[1] : "";
      if (name == "hold") state.hold = true;
      if (name == "hang") state.hang = true;
      if (name == "steer" && !value.empty()) state.steer_mode = value;
      if (name == "approval") state.approval = true;
      if (name == "deltas") state.deltas = true;
      if (name == "tokens-bad") state.tokens_bad = true;
      if (name == "tokens") {
        std::size_t start = 0;
        while (start < value.size()) {
          const std::size_t comma = value.find(',', start);
          const std::string pair = value.substr(start, comma == std::string::npos ? comma
                                                                                  : comma - start);
          const std::size_t slash = pair.find('/');
          if (slash != std::string::npos)
            state.tokens.emplace_back(pair.substr(0, slash), pair.substr(slash + 1));
          if (comma == std::string::npos) break;
          start = comma + 1;
        }
      }
      if (name == "answer" && !value.empty()) state.answer = fake::read_file(value);
    }
    state.active = true;
    state.next = Clock::now() + std::chrono::milliseconds(30);
    state.next_token = Clock::now();
    if (state.approval) {
      state.approval_pending = 2;
      const std::string base =
          "\"threadId\":" + json_escape(state.thread) + ",\"turnId\":" + json_escape(state.id);
      send("{\"id\":\"srv-" + std::to_string(++server_request) + "\","
           "\"method\":\"item/commandExecution/requestApproval\",\"params\":{" + base +
           ",\"itemId\":\"c1\",\"reason\":\"fake command\"}}");
      send("{\"id\":\"srv-" + std::to_string(++server_request) + "\","
           "\"method\":\"item/tool/requestUserInput\",\"params\":{" + base + "}}");
    }
    turn = std::move(state);
    respond(id, "{\"turn\":{\"id\":" + json_escape(turn->id) +
                    ",\"status\":\"inProgress\",\"items\":[]}}");
    send_notification("turn/started", "{\"threadId\":" + json_escape(turn->thread) +
                                          ",\"turn\":{\"id\":" + json_escape(turn->id) +
                                          ",\"status\":\"inProgress\",\"items\":[]}}");
  }

  void on_steer(const std::string& id, const std::string& params) {
    if (!turn || !turn->active) {
      fail(id, -32000, "No active turn");
      return;
    }
    const std::string expected = any_string_field(params, "expectedTurnId").value_or("");
    if (turn->steer_mode == "disconnect") {
      std::fflush(stdout);
      ExitProcess(0);
    }
    if (turn->steer_mode == "stale" || expected != turn->id) {
      fail(id, -32000, "stale turn id: no append");
      turn->hold = false;
      turn->next = Clock::now() + std::chrono::milliseconds(20);
      return;
    }
    if (turn->steer_mode == "mismatch") {
      respond(id, "{\"turnId\":\"wrong-turn\"}");
      turn->hold = false;
      turn->next = Clock::now() + std::chrono::milliseconds(20);
      return;
    }
    respond(id, "{\"turnId\":" + json_escape(turn->id) + "}");
    turn->hold = false;
    turn->next = Clock::now() + std::chrono::milliseconds(20);
  }

  void on_interrupt(const std::string& id, const std::string&) {
    if (!turn || !turn->active) {
      respond(id, "{}");
      return;
    }
    respond(id, "{}");
    const std::string base =
        "\"threadId\":" + json_escape(turn->thread) + ",\"turnId\":" + json_escape(turn->id);
    send_notification("turn/completed",
                      "{\"threadId\":" + json_escape(turn->thread) +
                          ",\"turn\":{\"id\":" + json_escape(turn->id) +
                          ",\"status\":\"interrupted\",\"items\":[]}}");
    turn->active = false;
    turn.reset();
  }

  void handle(const std::string& line) {
    log.line("in", line);
    const auto id = top_field(line, "id");
    const auto method = string_field(line, "method");
    const auto params = top_field(line, "params");
    if (!method) {
      // A response to one of the server's requests (approval etc.).
      if (id && turn && turn->active && turn->approval_pending > 0) {
        --turn->approval_pending;
        if (turn->approval_pending == 0)
          turn->next = Clock::now() + std::chrono::milliseconds(20);
      }
      return;
    }
    if (*method == "initialized" || !id) return;
    if (*method == "initialize") {
      respond(*id, "{\"userAgent\":\"nexus-fake/0.180.0\",\"codexHome\":\"C:/fake\"}");
    } else if (*method == "thread/start") {
      respond(*id, thread_result());
    } else if (*method == "thread/resume") {
      if (params) {
        if (const auto requested = string_field(*params, "threadId")) thread = *requested;
      }
      respond(*id, thread_result());
    } else if (*method == "turn/start") {
      start_turn(*id, params.value_or(""));
    } else if (*method == "turn/steer") {
      on_steer(*id, params.value_or(""));
    } else if (*method == "turn/interrupt") {
      on_interrupt(*id, params.value_or(""));
    } else if (*method == "account/rateLimits/read") {
      const std::string env = fake::env(L"NEXUS_FAKE_RATE_LIMITS");
      const std::string result =
          env.empty()
              ? "{\"rateLimitsByLimitId\":{\"codex\":{\"limitId\":\"codex\","
                "\"primary\":{\"usedPercent\":25,\"windowDurationMins\":300,\"resetsAt\":1800},"
                "\"secondary\":{\"usedPercent\":60,\"windowDurationMins\":10080,"
                "\"resetsAt\":604800}}},"
                "\"rateLimits\":{\"limitId\":\"codex\","
                "\"primary\":{\"usedPercent\":25,\"windowDurationMins\":300,\"resetsAt\":1800},"
                "\"secondary\":{\"usedPercent\":60,\"windowDurationMins\":10080,"
                "\"resetsAt\":604800}}}"
              : env;
      respond(*id, result);
    } else {
      fail(*id, -32601, "Method not found");
    }
  }

  int run() {
    std::thread reader([this] {
      std::string line;
      while (std::getline(std::cin, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        {
          const std::lock_guard lock(incoming_mutex);
          incoming.push_back(std::move(line));
        }
      }
      eof = true;
    });
    for (;;) {
      std::deque<std::string> lines;
      {
        const std::lock_guard lock(incoming_mutex);
        lines.swap(incoming);
      }
      for (const std::string& line : lines) handle(line);
      if (turn && turn->active) {
        auto now = Clock::now();
        if (turn->approval_pending == 0 && turn->deltas && !turn->deltas_sent &&
            now >= turn->next) {
          const std::string base = "\"threadId\":" + json_escape(turn->thread) +
                                   ",\"turnId\":" + json_escape(turn->id);
          send_notification("item/agentMessage/delta",
                            "{" + base + ",\"itemId\":\"i1\",\"delta\":\"he\"}");
          send_notification("item/agentMessage/delta",
                            "{" + base + ",\"itemId\":\"i1\",\"delta\":\"llo\"}");
          send_notification("item/completed",
                            "{" + base + ",\"completedAtMs\":0,\"item\":{\"type\":"
                             "\"agentMessage\",\"id\":\"i1\",\"text\":\"hello\"}}");
          turn->deltas_sent = true;
        }
        if (turn->approval_pending == 0 && turn->token_index < turn->tokens.size() &&
            now >= turn->next_token) {
          emit_tokens(*turn, turn->tokens[turn->token_index].first,
                      turn->tokens[turn->token_index].second);
          ++turn->token_index;
          turn->next_token = now + std::chrono::milliseconds(10);
        }
        const bool tokens_done = turn->tokens_bad ? true : turn->token_index >= turn->tokens.size();
        if (tokens_done && !turn->hold && !turn->hang && now >= turn->next) {
          complete_turn();
          continue;
        }
      }
      if (eof && (!turn || !turn->active)) break;
      Sleep(3);
    }
    reader.join();
    return 0;
  }
};

int run_exec(const std::vector<std::string>& args) {
  const std::string input = fake::read_stdin();
  const std::string folder = fake::env(L"NEXUS_FAKE_LOG");
  if (!folder.empty()) {
    const std::string path = folder + "/exec-" + std::to_string(GetCurrentProcessId()) + ".json";
    std::string text = "{\"cli\":\"codex-exec\",\"cwd\":" + json_escape(fake::current_directory()) +
                       ",\"args\":[";
    for (std::size_t i = 0; i < args.size(); ++i)
      text += (i ? "," : "") + json_escape(args[i]);
    text += "],\"stdin\":" + json_escape(input) + "}";
    FILE* f = nullptr;
    if (_wfopen_s(&f, fake::widen(path).c_str(), L"wb") == 0 && f) {
      std::fwrite(text.data(), 1, text.size(), f);
      std::fclose(f);
    }
  }
  bool hang = false;
  std::string answer;
  for (const auto& words : directive_lines(input)) {
    if (words[0] == "hang") hang = true;
    if (words[0] == "answer" && words.size() > 1) answer = fake::read_file(words[1]);
  }
  fake::out("{\"type\":\"thread.started\",\"thread_id\":\"T\"}\n{\"type\":\"turn.started\"}\n");
  if (hang) {
    Sleep(fake::kMaxLifeMs);
    return 0;
  }
  if (answer.empty())
    answer = "{\"status\":\"done\",\"summary\":\"fake\",\"report\":\"fake\",\"files_changed\":[],"
             "\"messages\":[],\"verdict\":\"none\",\"findings\":[]}";
  fake::out("{\"type\":\"item.completed\",\"item\":{\"id\":\"item_9\",\"type\":"
            "\"agent_message\",\"text\":" + json_escape(answer) + ",\"phase\":\"final_answer\"}}\n");
  fake::out("{\"type\":\"turn.completed\",\"usage\":{\"input_tokens\":100,\"output_tokens\":10}}\n");
  return 0;
}

}  // namespace

int main() {
  fake::binary_streams();
  const auto args = fake::arguments();
  bool app_server = false, exec = false;
  for (const std::string& arg : args) {
    if (arg == "app-server") app_server = true;
    if (arg == "exec") exec = true;
  }
  if (!args.empty() && args[0] == "--version") {
    fake::out("codex-cli 0.180.0-alpha.5.1\n");
    return 0;
  }
  if (app_server && !exec && args.size() > 1 && (args[1] == "--help" || args[1] == "-h")) {
    fake::out("Run the app server: codex app-server --listen stdio://\n");
    return 0;
  }
  if (exec && !app_server) return run_exec(args);
  if (app_server) {
    if (fake::env(L"NEXUS_FAKE_CODEX_APPSERVER_MODE") == "unsupported") {
      fake::err("app-server is not supported by this fake\n");
      return 2;
    }
    const std::string folder = fake::env(L"NEXUS_FAKE_LOG");
    const std::string path =
        folder.empty() ? std::string() : folder + "/appserver-" +
                                               std::to_string(GetCurrentProcessId()) + ".jsonl";
    Server server(path);
    return server.run();
  }
  fake::err("unknown mode\n");
  return 1;
}
