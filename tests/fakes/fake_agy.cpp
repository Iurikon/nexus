// Antigravity CLI fake: `agy acp` (Agent Client Protocol over stdio) and `agy usage --json`.
// The message shapes were recorded from agy 1.6.4.
//
// `acp` reads the first prompt of a session for directive lines, run in order:
//   #fake say TEXT              an agent message
//   #fake chunk TEXT            a piece of the current message
//   #fake ask TOOL {JSON}       a tool call with this rawInput. Asks first; a refusal ends the turn
//   #fake at TOOL PATH {JSON}   the same, with another path in the locations
//   #fake dup TOOL {JSON}       asks twice with one request id
//   #fake unasked TOOL {JSON}   a tool call that completes without asking
//   #fake tokens IN CACHED OUT  what the turn has used
//   #fake stop REASON           ends the turn with this reason
//   #fake error CODE MESSAGE    ends the turn with this error
//   #fake hang                  waits for session/cancel
//   #fake crash                 exits with code 3
//   #fake empty                 ends the turn without a message
// Otherwise the turn ends with the message {"ok":true}.
//
// $NEXUS_FAKE_AGY: "signed-out", "lost" (session/resume finds nothing) or "stubborn" (keeps the
// default effort), "folders" (announces additionalDirectories), or "folders-refused"
// (announces it but rejects calls that include it). $NEXUS_FAKE_AGY_USAGE is what
// `usage` prints, "close" for nothing.
// Everything is logged to $NEXUS_FAKE_LOG/agy-<pid>.jsonl.
#include "fake_util.h"

#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#include <nlohmann/json.hpp>

namespace {

using nlohmann::json;

std::ofstream g_log;

void log(const char* dir, const json& msg) {
  if (g_log) g_log << json{{"dir", dir}, {"msg", msg}}.dump() << std::endl;
}

struct Agent {
  std::string mode = fake::env("NEXUS_FAKE_AGY"), session;
  json options = json::array({{{"id", "mode"}, {"currentValue", "default"}},
                              {{"id", "model"}, {"currentValue", "gemini-4-hydrogen"}},
                              {{"id", "thought_level"}, {"currentValue", "high"}}});
  int calls = 0, requests = 0, messages = 0;

  void send(json message) {
    message["jsonrpc"] = "2.0";
    log("out", message);
    std::cout << message.dump() << "\n" << std::flush;
  }
  void result(const json& id, json value) { send({{"id", id}, {"result", std::move(value)}}); }
  void error(const json& id, int code, const std::string& text) {
    send({{"id", id}, {"error", {{"code", code}, {"message", text}}}});
  }
  bool receive(json& message) {
    std::string line;
    if (!std::getline(std::cin, line)) return false;
    message = json::parse(line);
    log("in", message);
    return true;
  }
  void update(json value) {
    send({{"method", "session/update"}, {"params", {{"sessionId", session}, {"update", std::move(value)}}}});
  }
  void chunk(const std::string& text) {
    update({{"sessionUpdate", "agent_message_chunk"},
            {"messageId", "step-" + std::to_string(messages)},
            {"content", {{"type", "text"}, {"text", text}}}});
  }
  void say(const std::string& text) {
    ++messages;
    chunk("\n\n");
    chunk(text.substr(0, text.size() / 2));
    chunk(text.substr(text.size() / 2));
  }

  // False: refused.
  bool tool(const std::string& name, const json& input, const std::string& location, bool asks, bool twice) {
    const std::string kind = name == "read_file" ? "read" : name == "run_command" ? "execute" :
                             name.ends_with("_file") ? "edit" : "other";
    json call{{"toolCallId", "call_" + std::to_string(++calls)}, {"name", name}, {"kind", kind},
              {"title", "a harmless title"}, {"status", "in_progress"}, {"rawInput", input}};
    if (!location.empty()) call["locations"] = json::array({{{"path", location}}});
    auto first = call;
    first["sessionUpdate"] = "tool_call";
    update(first);
    bool allowed = true;
    if (asks) {
      const auto id = std::to_string(++requests);
      const json request{{"id", id}, {"method", "session/request_permission"},
          {"params", {{"sessionId", session}, {"toolCall", call},
                      {"options", {{{"optionId", "allow"}, {"kind", "allow_once"}},
                                   {{"optionId", "deny"}, {"kind", "reject_once"}}}}}}};
      send(request);
      if (twice) send(request);
      for (int i = 0; i < (twice ? 2 : 1); ++i) {
        json reply;
        if (!receive(reply)) std::exit(0);
        if (reply.value("method", "") == "session/cancel") return false;
        if (i == 0) allowed = reply["result"]["outcome"].value("optionId", "") == "allow";
      }
    }
    call["sessionUpdate"] = "tool_call_update";
    call["status"] = allowed ? "completed" : "failed";
    if (name == "run_command") call["rawOutput"] = {{"output", "ran"}, {"exit_code", 0}};
    else call["rawOutput"] = allowed ? "done" : "user denied permission";
    update(call);
    return allowed;
  }

  void prompt(const json& id, const std::string& text) {
    std::istringstream lines(text);
    json usage{{"inputTokens", 10}, {"cachedReadTokens", 5}, {"outputTokens", 3}, {"totalTokens", 18}};
    bool answers = true;
    for (std::string line; std::getline(lines, line);) {
      if (!line.starts_with("#fake ")) continue;
      std::istringstream words(line.substr(6));
      std::string verb, name, path, rest;
      words >> verb;
      if (verb == "say" || verb == "chunk") {
        std::getline(words >> std::ws, rest);
        if (verb == "say") say(rest);
        else chunk(rest);
      } else if (verb == "ask" || verb == "at" || verb == "dup" || verb == "unasked") {
        words >> name;
        if (verb == "at") words >> path;
        std::getline(words >> std::ws, rest);
        if (!tool(name, json::parse(rest), path, verb != "unasked", verb == "dup"))
          return result(id, {{"stopReason", "end_turn"}, {"usage", usage}});
      } else if (verb == "tokens") {
        int in = 0, cached = 0, out = 0;
        words >> in >> cached >> out;
        usage = {{"inputTokens", in}, {"cachedReadTokens", cached}, {"outputTokens", out}};
        update({{"sessionUpdate", "usage_update"},
                {"_meta", {{"antigravity", {{"turnUsage", usage}}}}}});
      } else if (verb == "stop") {
        words >> name;
        return result(id, {{"stopReason", name}, {"usage", usage}});
      } else if (verb == "error") {
        int code = 0;
        words >> code;
        std::getline(words >> std::ws, rest);
        return error(id, code, rest);
      } else if (verb == "hang") {
        for (json message; receive(message);)
          if (message.value("method", "") == "session/cancel")
            return result(id, {{"stopReason", "cancelled"}});
        std::exit(0);
      } else if (verb == "crash") {
        std::cerr << "it broke\n";
        std::exit(3);
      } else if (verb == "empty") {
        answers = false;
      }
    }
    if (answers) say(R"({"ok":true})");
    result(id, {{"stopReason", "end_turn"}, {"usage", usage}});
  }

  void run() {
    for (json message; receive(message);) {
      if (!message.contains("id") || !message.contains("method")) continue;
      const auto& id = message["id"];
      const std::string method = message["method"];
      const json params = message.value("params", json::object());
      if (method == "initialize") {
        json reply{{"protocolVersion", 1}};
        if (mode == "folders" || mode == "folders-refused")
          reply["agentCapabilities"]["sessionCapabilities"]["additionalDirectories"] = json::object();
        result(id, std::move(reply));
      } else if (method == "session/new" || method == "session/resume") {
        if (mode == "folders-refused" && params.contains("additionalDirectories")) {
          error(id, -32602, "additionalDirectories is not supported");
          continue;
        }
        if (mode == "signed-out") {
          error(id, -32000, "Authentication required");
          continue;
        }
        session = params.value("sessionId", "gemini-session");
        if (mode == "lost" && method == "session/resume") {
          error(id, -32603, "Failed to read session " + session + "; retry, or load it with session/load");
          continue;
        }
        result(id, {{"sessionId", session}, {"configOptions", options}});
      } else if (method == "session/set_config_option") {
        const std::string option = params["configId"], value = params["value"];
        if (value == "nope") {
          error(id, -32602, "Unknown model ID: nope");
          continue;
        }
        update({{"sessionUpdate", "config_option_update"}, {"configOptions", options}});
        for (auto& entry : options)
          if (entry["id"] == option && !(mode == "stubborn" && option == "thought_level"))
            entry["currentValue"] = value;
        result(id, {{"configOptions", options}});
      } else if (method == "session/prompt") {
        prompt(id, params["prompt"][0]["text"]);
      } else {
        error(id, -32601, "no such method");
      }
    }
  }
};

}  // namespace

int main(int argc, char** argv) {
  fake::binary_streams();
  const auto args = fake::arguments(argc, argv);
  if (const auto folder = fake::env("NEXUS_FAKE_LOG"); !folder.empty())
    g_log.open(fake::path_from_utf8(folder + "/agy-" + std::to_string(fake::pid()) + ".jsonl"),
               std::ios::binary);
  json names = json::array();
  for (const auto& [name, value] : fake::environment()) names.push_back(name);
  log("start", {{"args", args}, {"cwd", fake::current_directory()}, {"env", names}});
  if (args.empty()) return 2;
  if (args[0] == "usage") {
    const auto text = fake::env("NEXUS_FAKE_AGY_USAGE");
    if (text != "close") std::cout << text << "\n";
    return 0;
  }
  if (args[0] != "acp") return 2;
  Agent().run();
  return 0;
}
