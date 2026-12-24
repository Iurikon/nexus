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
// Default answer: a report, or for the plan schema a plan without tasks.
#include "fake_util.h"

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

struct Directives {
  std::string replay, answer, say, stderr_line;
  bool leak = false, hang = false;
  DWORD hang_ms = fake::kMaxLifeMs;
  int exit_code = 0;
};

Directives read_directives(std::string_view prompt) {
  Directives d;
  while (!prompt.empty()) {
    const auto end = prompt.find('\n');
    std::string_view line = prompt.substr(0, end);
    prompt = end == std::string_view::npos ? std::string_view{} : prompt.substr(end + 1);
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    if (!line.starts_with("#fake ")) continue;
    line.remove_prefix(6);
    const auto space = line.find(' ');
    const auto name = line.substr(0, space);
    const std::string value(space == std::string_view::npos ? "" : line.substr(space + 1));
    if (name == "replay") d.replay = value;
    if (name == "answer") d.answer = value;
    if (name == "say") d.say = value;
    if (name == "stderr") d.stderr_line = value;
    if (name == "exit") d.exit_code = std::stoi(value);
    if (name == "leak") d.leak = true;
    if (name == "hang") {
      d.hang = true;
      if (!value.empty()) d.hang_ms = std::stoul(value) * 1000;
    }
  }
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
