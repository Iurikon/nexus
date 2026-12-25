// Stands in for claude.exe and codex.exe in tests. No network, no real provider.
//
// With "exec" as first argument it speaks the Codex stream format, else Claude's.
// It first writes what it was given to $NEXUS_FAKE_LOG/<pid>.json:
//   {"pid","cli","cwd","args":[],"stdin","env":{},"schema_file","schema_text"}
// Then it answers. Lines of the prompt that start with "#fake " change how:
//   #fake replay <file>   copy the file to stdout instead of the default answer
//   #fake answer <file>   the final answer, a JSON object
//   #fake say <text>      one text message before the answer
//   #fake leak            print $ANTHROPIC_AUTH_TOKEN on stdout and stderr, exit 1
//   #fake stderr <text>   one line on stderr
//   #fake exit <code>     exit code
//   #fake hang [seconds]  start, then sleep; 20 s if not given
//   #fake lost            answer as a CLI that does not know the resumed session
//   #fake ask <tool> <arg...> [| modifiers]
//       Claude host protocol (section 6.3): send a can_use_tool control_request and wait for
//       its control_response. Tools: Read <path>, Glob <pattern>, Grep <pattern>,
//       Edit <path>, Write <path>, Bash <command>, StructuredOutput, or any other name.
//       Modifiers: id=<request id>, path=<path for Glob/Grep>, secret[=<ENVNAME>] (replace
//       $SECRET in the argument), cancel (send control_cancel_request), exit (end the child),
//       repeat (send the same request_id twice).
//   #fake ask-unknown <subtype> [| modifiers]
//   #fake ask-malformed [| modifiers]
// When the new Claude host options are sent, stdin carries the stream-json user message
// first and stays open for control responses; every line read and written is logged to
// $NEXUS_FAKE_LOG/claude-io-<pid>.jsonl as {"dir":"in"|"out","line":<text>}.
// With $NEXUS_FAKE_CLAUDE_REJECT_HOST set, a run with --permission-prompts host exits 2
// before writing any stream event, like an older CLI that rejects the option.
// Default answer: a report, or for the plan schema a plan without tasks.
#include "fake_util.h"
#include "../nexus_spec_constants.h"

#include <cstdlib>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {

std::string quoted(std::string_view s) {
  std::string out = "\"";
  for (const char c : s) {
    if (c == '"' || c == '\\') {
      out += '\\';
      out += c;
    } else if (static_cast<unsigned char>(c) < 0x20) {
      char buffer[8];
      sprintf_s(buffer, "\\u%04x", static_cast<unsigned>(static_cast<unsigned char>(c)));
      out += buffer;
    } else {
      out += c;
    }
  }
  return out + "\"";
}

std::string value_after(const std::vector<std::string>& args, std::string_view flag) {
  for (std::size_t i = 0; i + 1 < args.size(); ++i)
    if (args[i] == flag) return args[i + 1];
  return {};
}

bool has_arg(const std::vector<std::string>& args, std::string_view flag) {
  for (const std::string& arg : args)
    if (arg == flag) return true;
  return false;
}

// Decodes one JSON string that starts at raw[pos] == '"'. Returns the index after it.
bool decode_string_at(std::string_view raw, std::size_t pos, std::string& out,
                      std::size_t& end) {
  if (pos >= raw.size() || raw[pos] != '"') return false;
  out.clear();
  for (std::size_t i = pos + 1; i < raw.size(); ++i) {
    char c = raw[i];
    if (c == '"') {
      end = i + 1;
      return true;
    }
    if (c != '\\') {
      out += c;
      continue;
    }
    if (++i >= raw.size()) return false;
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
        if (i + 4 >= raw.size()) return false;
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
  return false;
}

// The value of the first string field with this name anywhere in a JSON line.
std::string json_string_field(std::string_view text, std::string_view key) {
  const std::string needle = "\"" + std::string(key) + "\"";
  for (std::size_t at = text.find(needle); at != std::string_view::npos;
       at = text.find(needle, at + 1)) {
    std::size_t i = at + needle.size();
    while (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == '\r' ||
                               text[i] == '\n'))
      ++i;
    if (i >= text.size() || text[i] != ':') continue;
    ++i;
    while (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == '\r' ||
                               text[i] == '\n'))
      ++i;
    std::string value;
    std::size_t end = 0;
    if (decode_string_at(text, i, value, end)) return value;
  }
  return {};
}

std::string trim(std::string text) {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r'))
    text.erase(text.begin());
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r'))
    text.pop_back();
  return text;
}

std::vector<std::string> split(std::string_view text, std::string_view on) {
  std::vector<std::string> out;
  std::size_t start = 0;
  while (start <= text.size()) {
    const std::size_t at = text.find(on, start);
    out.push_back(std::string(text.substr(start, at == std::string_view::npos ? at : at - start)));
    if (at == std::string_view::npos) break;
    start = at + on.size();
  }
  return out;
}

struct Ask {
  std::string kind = "can_use_tool";  // can_use_tool, unknown, malformed
  std::string tool, arg, subtype, id, path;
  bool cancel = false, exit_after = false, repeat = false;
  std::size_t index = 0;
};

struct Directives {
  std::string replay, answer, say, stderr_line;
  bool leak = false, hang = false, lost = false;
  DWORD hang_ms = fake::kMaxLifeMs;
  int exit_code = 0;
  std::vector<Ask> asks;
};

std::vector<std::vector<std::string>> prompt_lines(std::string_view prompt) {
  std::vector<std::vector<std::string>> out;
  while (!prompt.empty()) {
    const auto end = prompt.find('\n');
    std::string_view line = prompt.substr(0, end);
    prompt = end == std::string_view::npos ? std::string_view{} : prompt.substr(end + 1);
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    if (!line.starts_with("#fake ")) continue;
    line.remove_prefix(6);
    const auto space = line.find(' ');
    const auto name = line.substr(0, space);
    std::string value(space == std::string_view::npos ? "" : line.substr(space + 1));
    out.push_back({std::string(name), std::move(value)});
  }
  return out;
}

Ask parse_ask(const std::string& kind, std::string value) {
  Ask ask;
  ask.kind = kind;
  const std::string secret_value = fake::env(L"ANTHROPIC_AUTH_TOKEN");
  std::string env_name;
  bool secret = false;
  const auto parts = split(value, " | ");
  value = trim(parts.empty() ? "" : parts[0]);
  for (std::size_t i = 1; i < parts.size(); ++i) {
    const std::string part = trim(parts[i]);
    if (part == "cancel") ask.cancel = true;
    else if (part == "exit") ask.exit_after = true;
    else if (part == "repeat") ask.repeat = true;
    else if (part == "secret") {
      secret = true;
      env_name = "ANTHROPIC_AUTH_TOKEN";
    } else if (part.starts_with("secret=")) {
      secret = true;
      env_name = part.substr(7);
    } else if (part.starts_with("id=")) {
      ask.id = part.substr(3);
    } else if (part.starts_with("path=")) {
      ask.path = part.substr(5);
    }
  }
  if (secret) {
    std::wstring wide_name;
    for (const char c : env_name) wide_name.push_back(static_cast<wchar_t>(c));
    const std::string value_of = env_name == "ANTHROPIC_AUTH_TOKEN"
                                     ? secret_value
                                     : fake::env(wide_name.c_str());
    for (std::size_t at; (at = value.find("$SECRET")) != std::string::npos;)
      value.replace(at, 7, value_of);
  }
  if (kind == "can_use_tool") {
    const auto space = value.find(' ');
    ask.tool = trim(value.substr(0, space));
    ask.arg = space == std::string::npos ? "" : trim(value.substr(space + 1));
  } else if (kind == "unknown") {
    ask.subtype = value;
  }
  return ask;
}

Directives read_directives(std::string_view prompt) {
  Directives d;
  for (const auto& words : prompt_lines(prompt)) {
    const std::string& name = words[0];
    const std::string& value = words[1];
    if (name == "replay") d.replay = value;
    if (name == "answer") d.answer = value;
    if (name == "say") d.say = value;
    if (name == "stderr") d.stderr_line = value;
    if (name == "exit") d.exit_code = std::stoi(value);
    if (name == "leak") d.leak = true;
    if (name == "lost") d.lost = true;
    if (name == "hang") {
      d.hang = true;
      if (!value.empty()) d.hang_ms = std::stoul(value) * 1000;
    }
    if (name == "ask") d.asks.push_back(parse_ask("can_use_tool", value));
    if (name == "ask-unknown") d.asks.push_back(parse_ask("unknown", value));
    if (name == "ask-malformed") d.asks.push_back(parse_ask("malformed", value));
  }
  for (std::size_t i = 0; i < d.asks.size(); ++i)
    if (d.asks[i].id.empty()) d.asks[i].id = "r" + std::to_string(i + 1);
  return d;
}

// Codex App Server probe on the generic fake: say no at once and do not wait for stdin.
bool app_server_probe(const std::vector<std::string>& args) {
  bool app = false, exec = false;
  for (std::size_t i = 0; i < args.size(); ++i) {
    if (args[i] == "app-server") app = true;
    if (args[i] == "exec") exec = true;
  }
  return app && !exec;
}

// Every stdin line read and stdout JSON line written in the host protocol.
struct IoLog {
  std::FILE* file = nullptr;
  IoLog() {
    const std::string folder = fake::env(L"NEXUS_FAKE_LOG");
    if (folder.empty()) return;
    const std::wstring path = fake::widen(folder + "/claude-io-" +
                                          std::to_string(GetCurrentProcessId()) + ".jsonl");
    file = _wfsopen(path.c_str(), L"wb", _SH_DENYNO);
  }
  ~IoLog() {
    if (file) std::fclose(file);
  }
  void line(const char* dir, std::string_view raw) {
    if (!file) return;
    const std::string text = "{\"dir\":\"" + std::string(dir) + "\",\"line\":" + quoted(raw) + "}\n";
    std::fwrite(text.data(), 1, text.size(), file);
    std::fflush(file);
  }
};

void host_out(IoLog& io, std::string_view raw) {
  io.line("out", raw);
  fake::out(raw);
  fake::out("\n");
}

bool write_log(bool codex, const std::vector<std::string>& args, const std::string& in,
               const std::string& schema_file, const std::string& schema_text) {
  const std::string folder = fake::env(L"NEXUS_FAKE_LOG");
  if (folder.empty()) return true;
  const std::string pid = std::to_string(GetCurrentProcessId());
  std::string text = "{\"pid\":" + pid + ",\"cli\":" + (codex ? "\"codex\"" : "\"claude\"") +
                     ",\"cwd\":" + quoted(fake::current_directory()) + ",\"args\":[";
  for (std::size_t i = 0; i < args.size(); ++i) text += (i ? "," : "") + quoted(args[i]);
  text += "],\"stdin\":" + quoted(in) + ",\"env\":{";
  bool first = true;
  for (const auto& [name, value] : fake::environment()) {
    text += (first ? "" : ",") + quoted(name) + ":" + quoted(value);
    first = false;
  }
  text += "},\"schema_file\":" + quoted(schema_file) + ",\"schema_text\":" + quoted(schema_text) + "}";

  // Renamed when complete, so a reader never sees half of it.
  const std::wstring path = fake::widen(folder + "/" + pid);
  const std::wstring temporary = path + L".tmp";
  FILE* f = nullptr;
  if (_wfopen_s(&f, temporary.c_str(), L"wb") != 0 || !f) return false;
  const bool written = std::fwrite(text.data(), 1, text.size(), f) == text.size();
  const bool closed = std::fclose(f) == 0;
  if (written && closed &&
      MoveFileExW(temporary.c_str(), (path + L".json").c_str(), MOVEFILE_REPLACE_EXISTING)) {
    return true;
  }
  DeleteFileW(temporary.c_str());
  return false;
}

void say(bool codex, std::string_view text, bool final) {
  if (codex)
    fake::out("{\"type\":\"item.completed\",\"item\":{\"id\":\"item_" +
              std::string(final ? "9" : "0") + "\",\"type\":\"agent_message\",\"text\":" +
              quoted(text) + ",\"phase\":\"" + (final ? "final_answer" : "commentary") + "\"}}\n");
  else
    fake::out("{\"type\":\"assistant\",\"message\":{\"role\":\"assistant\",\"content\":[{\"type\":"
              "\"text\",\"text\":" + quoted(text) + "}]},\"parent_tool_use_id\":null}\n");
}

std::string ask_input(const Ask& ask) {
  if (ask.tool == "Read" || ask.tool == "Edit" || ask.tool == "Write") {
    std::string out = "{\"file_path\":" + quoted(ask.arg);
    if (ask.tool == "Edit") out += ",\"old_string\":\"a\",\"new_string\":\"b\"";
    if (ask.tool == "Write") out += ",\"content\":\"x\"";
    return out + "}";
  }
  if (ask.tool == "Glob" || ask.tool == "Grep") {
    std::string out = "{\"pattern\":" + quoted(ask.arg);
    if (!ask.path.empty()) out += ",\"path\":" + quoted(ask.path);
    return out + "}";
  }
  if (ask.tool == "Bash") return "{\"command\":" + quoted(ask.arg) + "}";
  if (ask.tool == "StructuredOutput") return "{\"answer\":\"x\"}";
  return "{\"value\":" + quoted(ask.arg) + "}";
}

std::string control_request(const Ask& ask) {
  if (ask.kind == "unknown")
    return "{\"type\":\"control_request\",\"request_id\":" + quoted(ask.id) +
           ",\"request\":{\"subtype\":" + quoted(ask.subtype) + "}}";
  return "{\"type\":\"control_request\",\"request_id\":" + quoted(ask.id) +
         ",\"request\":{\"subtype\":\"can_use_tool\",\"tool_name\":" + quoted(ask.tool) +
         ",\"input\":" + ask_input(ask) + "}}";
}

bool read_line(std::string& line) {
  if (!std::getline(std::cin, line)) return false;
  if (!line.empty() && line.back() == '\r') line.pop_back();
  return true;
}

// Reads stdin until `wanted` control responses with this request_id have arrived.
void wait_responses(IoLog& io, const std::string& id, int wanted) {
  int seen = 0;
  std::string line;
  while (seen < wanted && read_line(line)) {
    io.line("in", line);
    if (line.find("control_response") == std::string::npos) continue;
    if (json_string_field(line, "request_id") == id) ++seen;
  }
}

void run_asks(IoLog& io, const std::vector<Ask>& asks) {
  for (const Ask& ask : asks) {
    std::string line = control_request(ask);
    if (ask.kind == "malformed") {
      host_out(io, "{\"type\":\"control_request\",\"request_id\":" + quoted(ask.id));
      continue;
    }
    host_out(io, line);
    if (ask.exit_after) {
      Sleep(150);  // let the host open the card before the child disappears
      std::fflush(nullptr);
      ExitProcess(0);
    }
    if (ask.cancel) {
      Sleep(120);
      host_out(io, "{\"type\":\"control_cancel_request\",\"request_id\":" + quoted(ask.id) + "}");
      Sleep(120);
      continue;
    }
    if (ask.repeat) {
      host_out(io, line);
      wait_responses(io, ask.id, 2);
      Sleep(100);
      continue;
    }
    wait_responses(io, ask.id, 1);
  }
}

std::string host_prompt() {
  std::string line;
  if (!read_line(line)) return {};
  return json_string_field(line, "text");
}

int run_host(const std::vector<std::string>& args, std::string& in, std::string& schema_file,
             std::string& schema) {
  IoLog io;
  in = host_prompt();
  schema = value_after(args, "--json-schema");
  if (!write_log(false, args, in, schema_file, schema)) {
    std::fputs("Could not publish fake CLI log\n", stderr);
    return 1;
  }
  const Directives d = read_directives(in);

  std::string session = value_after(args, "--resume");
  if (session.empty()) session = "session-" + std::to_string(GetCurrentProcessId());

  if (!d.stderr_line.empty()) fake::err(d.stderr_line + "\n");
  if (!d.replay.empty()) {
    const std::string text = fake::read_file(d.replay);
    io.line("out", text);
    fake::out(text);
    return d.exit_code;
  }
  if (d.lost) {
    host_out(io, "{\"type\":\"result\",\"subtype\":\"error_during_execution\",\"is_error\":true,"
                 "\"result\":" + quoted(std::string(nexus_test::kClaudeUnknownSession) +
                                        " with session ID: " + session) +
                 ",\"errors\":[" + quoted(std::string(nexus_test::kClaudeUnknownSession) +
                                          " with session ID: " + session) + "]"
                 ",\"total_cost_usd\":0,\"usage\":{\"input_tokens\":0,\"output_tokens\":0}}");
    return 1;
  }

  host_out(io, "{\"type\":\"system\",\"subtype\":\"init\",\"session_id\":" + quoted(session) + "}");
  if (d.hang) {
    Sleep(d.hang_ms);
    return 0;
  }
  if (!d.say.empty()) say(false, d.say, false);
  if (d.leak) {
    const std::string token = fake::env(L"ANTHROPIC_AUTH_TOKEN");
    say(false, "my token is " + token, false);
    fake::err("cannot use token " + token + "\n");
    return 1;
  }
  run_asks(io, d.asks);

  std::string answer = d.answer.empty() ? "" : fake::read_file(d.answer);
  if (answer.empty())
    answer = schema.find("\"tasks\"") != std::string::npos
                 ? "{\"reply\":\"fake reply\",\"tasks\":[]}"
                 : "{\"status\":\"done\",\"summary\":\"fake summary\",\"report\":\"fake report\","
                   "\"files_changed\":[],\"messages\":[],\"verdict\":\"none\",\"findings\":[]}";
  for (char& c : answer)
    if (c == '\n' || c == '\r') c = ' ';

  host_out(io, "{\"type\":\"result\",\"subtype\":\"success\",\"is_error\":false,\"result\":" +
                   quoted(answer) + ",\"structured_output\":" + answer +
                   ",\"total_cost_usd\":0.5,\"usage\":{\"input_tokens\":100,\"output_tokens\":10}}");
  return d.exit_code;
}

}  // namespace

int main() {
  fake::binary_streams();
  const auto args = fake::arguments();
  if (!args.empty() && args[0] == "--version") {
    fake::out("codex-cli 0.0.0\n");
    return 0;
  }
  if (app_server_probe(args)) {
    fake::err("app-server unsupported\n");
    return 2;
  }
  const bool codex = !args.empty() && args[0] == "exec";
  const bool host = !codex && has_arg(args, nexus_test::kInputFormatFlag);

  if (!codex && host && fake::env(L"NEXUS_FAKE_CLAUDE_REJECT_HOST") == "1") {
    write_log(false, args, "", "", "");
    fake::err("error: unknown option '--permission-prompts'\n");
    return 2;
  }
  if (!codex && host) {
    std::string in, schema_file, schema;
    return run_host(args, in, schema_file, schema);
  }

  const std::string in = fake::read_stdin();
  const std::string schema_file = value_after(args, "--output-schema");
  const std::string schema =
      codex ? fake::read_file(schema_file) : value_after(args, "--json-schema");
  if (!write_log(codex, args, in, schema_file, schema)) {
    std::fputs("Could not publish fake CLI log\n", stderr);
    return 1;
  }
  const Directives d = read_directives(in);

  std::string session = value_after(args, codex ? "resume" : "--resume");
  if (session.empty()) session = "session-" + std::to_string(GetCurrentProcessId());

  if (!d.stderr_line.empty()) fake::err(d.stderr_line + "\n");
  if (!d.replay.empty()) {
    fake::out(fake::read_file(d.replay));
    return d.exit_code;
  }
  if (d.lost && !codex) {
    fake::out("{\"type\":\"result\",\"subtype\":\"error_during_execution\",\"is_error\":true,"
              "\"result\":" + quoted(std::string(nexus_test::kClaudeUnknownSession) +
                                     " with session ID: " + session) +
              ",\"errors\":[" + quoted(std::string(nexus_test::kClaudeUnknownSession) +
                                       " with session ID: " + session) + "]"
              ",\"total_cost_usd\":0,\"usage\":{\"input_tokens\":0,\"output_tokens\":0}}\n");
    return 1;
  }

  if (codex)
    fake::out("{\"type\":\"thread.started\",\"thread_id\":" + quoted(session) +
              "}\n{\"type\":\"turn.started\"}\n");
  else
    fake::out("{\"type\":\"system\",\"subtype\":\"init\",\"session_id\":" + quoted(session) + "}\n");

  if (d.hang) {
    Sleep(d.hang_ms);
    return 0;
  }
  if (!d.say.empty()) say(codex, d.say, false);
  if (d.leak) {
    const std::string token = fake::env(L"ANTHROPIC_AUTH_TOKEN");
    say(codex, "my token is " + token, false);
    fake::err("cannot use token " + token + "\n");
    return 1;
  }

  std::string answer = d.answer.empty() ? "" : fake::read_file(d.answer);
  if (answer.empty())
    answer = schema.find("\"tasks\"") != std::string::npos
                 ? "{\"reply\":\"fake reply\",\"tasks\":[]}"
                 : "{\"status\":\"done\",\"summary\":\"fake summary\",\"report\":\"fake report\","
                   "\"files_changed\":[],\"messages\":[],\"verdict\":\"none\",\"findings\":[]}";
  for (char& c : answer)
    if (c == '\n' || c == '\r') c = ' ';

  if (codex) {
    say(true, answer, true);
    fake::out("{\"type\":\"turn.completed\",\"usage\":{\"input_tokens\":100,\"output_tokens\":10}}\n");
  } else {
    fake::out("{\"type\":\"result\",\"subtype\":\"success\",\"is_error\":false,\"result\":" +
              quoted(answer) + ",\"structured_output\":" + answer +
              ",\"total_cost_usd\":0.5,\"usage\":{\"input_tokens\":100,\"output_tokens\":10}}\n");
  }
  return d.exit_code;
}
