// Done checks R1 to R10 of docs/design/nexus.md, and the rules under `nexus/process.h`.
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <tlhelp32.h>

#include <doctest/doctest.h>
#include <nexus/process.h>

#include <atomic>
#include <barrier>
#include <cstdio>
#include <fstream>
#include <stop_token>
#include <thread>

#pragma comment(lib, "shell32.lib")

using namespace std::chrono_literals;
using nexus::ProcessExit;
using nexus::ProcessSpec;
using Reason = nexus::ProcessExit::Reason;
using Clock = std::chrono::steady_clock;

namespace doctest {
template <>
struct StringMaker<Reason> {
  static String convert(Reason r) {
    switch (r) {
      case Reason::exited: return "exited";
      case Reason::start_failed: return "start_failed";
      case Reason::cancelled: return "cancelled";
      case Reason::idle_timeout: return "idle_timeout";
      case Reason::total_timeout: return "total_timeout";
    }
    return "?";
  }
};
}  // namespace doctest

// Upper time limits leave room for a stall of 5 s that Windows shows here now and then when
// programs start at the same moment. Where a check names a time, it is counted from when the
// child is known to run.

namespace {

long long ms_since(Clock::time_point start) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
}

// run_process blocks. If it never returns, end this program instead of hanging the suite.
class Watchdog {
 public:
  explicit Watchdog(const char* what, std::chrono::milliseconds limit = 20s)
      : thread_([what, limit](std::stop_token stop) {
          const auto end = Clock::now() + limit;
          while (!stop.stop_requested()) {
            if (Clock::now() > end) {
              std::fprintf(stderr, "WATCHDOG: %s did not return\n", what);
              std::fflush(stderr);
              TerminateProcess(GetCurrentProcess(), 99);
            }
            std::this_thread::sleep_for(20ms);
          }
        }) {}

 private:
  std::jthread thread_;
};

std::string variable(const char* name) {
  char buffer[4096];
  const DWORD n = GetEnvironmentVariableA(name, buffer, sizeof buffer);
  return n < sizeof buffer ? std::string(buffer, n) : std::string();
}

ProcessSpec child(std::vector<std::string> args) {
  ProcessSpec spec;
  spec.exe = std::filesystem::path(NEXUS_FAKES) / "fake_child.exe";
  spec.args = std::move(args);
  spec.cwd = std::filesystem::temp_directory_path();
  spec.env = {{"SystemRoot", variable("SystemRoot")}};
  spec.total_timeout = 10s;              // a second guard; tests of limits set their own
  return spec;
}

struct Result {
  ProcessExit exit;
  std::vector<std::string> lines;
  long long ms = 0;                      // the whole call
  long long ms_from_first_line = 0;
};

Result run(const ProcessSpec& spec, std::stop_token stop = {},
           const std::function<void(std::string_view)>& also = {}) {
  Result r;
  const auto start = Clock::now();
  auto first_line = start;
  r.exit = nexus::run_process(spec, stop, [&](std::string_view line) {
    if (r.lines.empty()) first_line = Clock::now();
    r.lines.emplace_back(line);
    if (also) also(line);
  });
  r.ms = ms_since(start);
  r.ms_from_first_line = ms_since(first_line);
  return r;
}

// A process leaves its job a moment before its handle is signalled.
constexpr DWORD kSettleMs = 250;

// Opens the processes that a child names in lines like "child 123" while they live, so
// that a pid used again later cannot confuse the test.
class Family {
 public:
  ~Family() {
    for (const HANDLE h : handles_) {
      if (WaitForSingleObject(h, 0) == WAIT_TIMEOUT) TerminateProcess(h, 98);
      CloseHandle(h);
    }
  }
  void see(std::string_view line) {
    for (const std::string_view tag : {"child ", "grandchild "}) {
      if (!line.starts_with(tag)) continue;
      const DWORD pid = std::stoul(std::string(line.substr(tag.size())));
      if (const HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, pid))
        handles_.push_back(h);
    }
  }
  std::size_t size() const { return handles_.size(); }
  bool gone_within(DWORD ms) const {
    const auto end = GetTickCount64() + ms;
    for (const HANDLE h : handles_) {
      const auto now = GetTickCount64();
      if (WaitForSingleObject(h, now < end ? static_cast<DWORD>(end - now) : 0) != WAIT_OBJECT_0)
        return false;
    }
    return true;
  }

 private:
  std::vector<HANDLE> handles_;
};

// Fakes that this program started and that still live, also those that never wrote a line.
int living_children() {
  int count = 0;
  const HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  PROCESSENTRY32W entry{};
  entry.dwSize = sizeof entry;
  for (BOOL more = Process32FirstW(all, &entry); more; more = Process32NextW(all, &entry))
    count += entry.th32ParentProcessID == GetCurrentProcessId() &&
             std::wstring_view(entry.szExeFile) == L"fake_child.exe";
  CloseHandle(all);
  return count;
}

unsigned long long hash(std::string_view s) {      // FNV-1a, as in fake_child
  unsigned long long h = 14695981039346656037ull;
  for (const unsigned char c : s) h = (h ^ c) * 1099511628211ull;
  return h;
}

std::string numbered_line(char tag, int i) {
  std::string line = tag + std::to_string(i) + ":";
  line.resize(1023, tag);
  return line;
}

const std::vector<std::string> kAwkward = {
    "a b", "c\"d", "e\\", "f\\\"g", "", "\xC4\x8D \xC5\xA1",
    R"({"type":"object","properties":{"a b":{"type":"string","pattern":"^\\d+\\\\$"}},"required":["a b"]})",
    "two words\\", "tab\there"};

}  // namespace

TEST_CASE("R1 the child receives awkward arguments unchanged") {
  Watchdog dog("R1");
  auto args = kAwkward;
  args.insert(args.begin(), "args");
  const Result r = run(child(args));
  std::vector<std::string> expected;
  for (const auto& a : kAwkward) expected.push_back("[" + a + "]");
  CHECK(r.lines == expected);
  CHECK(r.exit.reason == Reason::exited);
  CHECK(r.exit.code == 0);
}

TEST_CASE("R1 quote_arguments is undone by CommandLineToArgvW") {
  const std::filesystem::path exe = L"C:\\Program Files\\some tool\\x.exe";
  const std::wstring line = nexus::quote_arguments(exe, kAwkward);
  REQUIRE_FALSE(line.empty());           // an empty line would give this program's own name
  int count = 0;
  wchar_t** list = CommandLineToArgvW(line.c_str(), &count);
  REQUIRE(list != nullptr);
  std::vector<std::u8string> got;
  for (int i = 0; i < count; ++i) got.push_back(std::filesystem::path(list[i]).u8string());
  LocalFree(list);
  std::vector<std::u8string> expected = {exe.u8string()};
  for (const auto& a : kAwkward) expected.emplace_back(a.begin(), a.end());
  CHECK((got == expected));
}

TEST_CASE("a command line over 32,767 characters does not start") {
  Watchdog dog("long command line");
  const Result r = run(child({"args", std::string(33'000, 'x')}));
  CHECK(r.exit.reason == Reason::start_failed);
  CHECK(r.exit.error == "Command line too long");
  CHECK(r.lines.empty());
}

TEST_CASE("the child gets exactly the given environment and working folder") {
  Watchdog dog("environment");
  SetEnvironmentVariableA("NEXUS_TEST_PARENT_ONLY", "1");
  ProcessSpec spec = child({"where"});
  spec.cwd = std::filesystem::temp_directory_path() /
             (L"nexus-\u010D \u0161-" + std::to_wstring(GetCurrentProcessId()));
  std::filesystem::create_directories(spec.cwd);
  spec.env["b_lower"] = "2";
  spec.env["NAME"] = "\xC4\x8D=\xC5\xA1";
  const Result r = run(spec);
  SetEnvironmentVariableA("NEXUS_TEST_PARENT_ONLY", nullptr);
  std::filesystem::remove(spec.cwd);

  REQUIRE(r.lines.size() >= 1);
  const auto cwd = spec.cwd.u8string();
  CHECK(r.lines[0] == "cwd " + std::string(cwd.begin(), cwd.end()));
  std::vector<std::string> variables(r.lines.begin() + 1, r.lines.end());
  std::sort(variables.begin(), variables.end());
  std::vector<std::string> expected = {"NAME=\xC4\x8D=\xC5\xA1",
                                       "SystemRoot=" + variable("SystemRoot"), "b_lower=2"};
  CHECK(variables == expected);
}

TEST_CASE("R2 5 MB each way does not deadlock and all arrives") {
  Watchdog dog("R2");
  ProcessSpec spec = child({"flood"});
  while (spec.stdin_text.size() < 5 * 1024 * 1024)
    spec.stdin_text += std::to_string(spec.stdin_text.size()) + "\n";
  const Result r = run(spec);

  CHECK(r.exit.reason == Reason::exited);
  REQUIRE(r.lines.size() == 5121);
  int wrong = 0;
  for (int i = 0; i < 5120; ++i) wrong += r.lines[i] != numbered_line('o', i);
  CHECK(wrong == 0);
  CHECK(r.lines[5120] == "stdin " + std::to_string(spec.stdin_text.size()) + " " +
                             std::to_string(hash(spec.stdin_text)));
  std::string tail;
  for (int i = 5112; i < 5120; ++i) tail += numbered_line('e', i) + "\n";
  CHECK(tail.size() == 8192);
  CHECK((r.exit.stderr_tail == tail));
}

TEST_CASE("R3 lines are whole however the output is cut") {
  Watchdog dog("R3");
  const auto caller = std::this_thread::get_id();
  bool same_thread = true;
  const Result r = run(child({"split"}), {}, [&](std::string_view) {
    same_thread = same_thread && std::this_thread::get_id() == caller;
  });
  CHECK(r.lines == std::vector<std::string>{"a\xC4\x8D" "b", "second", "last"});
  CHECK(same_thread);
}

TEST_CASE("broken UTF-8 becomes U+FFFD") {
  Watchdog dog("broken UTF-8");
  CHECK(run(child({"broken-utf8"})).lines == std::vector<std::string>{"a\xEF\xBF\xBD" "b"});
}

// docs/design/source-control.md, 2.1 and acceptance check 1: on_bytes gets every byte
// unchanged, on the calling thread, and on_line is never called.
TEST_CASE("on_bytes receives raw bytes unchanged and suppresses on_line") {
  Watchdog dog("on_bytes");
  ProcessSpec spec = child({"raw-bytes"});
  const auto caller = std::this_thread::get_id();
  std::string bytes;
  bool same_thread = true;
  bool line_called = false;
  spec.on_bytes = [&](std::string_view chunk) {
    same_thread = same_thread && std::this_thread::get_id() == caller;
    bytes.append(chunk);
  };
  const ProcessExit exit = nexus::run_process(
      spec, {}, [&](std::string_view) { line_called = true; });
  CHECK(exit.reason == Reason::exited);
  CHECK(exit.code == 0);
  CHECK(bytes == std::string("a\r\n\n\0b", 6));
  CHECK(same_thread);
  CHECK_FALSE(line_called);
}

TEST_CASE("a line over 16 MiB is dropped whole, a line of 1 MiB is not") {
  Watchdog dog("long line");
  const Result r = run(child({"long-line"}));
  REQUIRE(r.lines.size() == 3);
  CHECK(r.lines[0] == "before");
  CHECK(r.lines[1].size() == 1024 * 1024);
  CHECK(r.lines[2] == "after");
}

TEST_CASE("R4 stop ends the child and its grandchild within 2 s") {
  Watchdog dog("R4");
  Family family;
  std::atomic<bool> ready = false;
  std::atomic<long long> stopped_at = 0;
  const auto start = Clock::now();
  std::stop_source stop;
  std::jthread stopper([&](std::stop_token quit) {
    while (!ready && !quit.stop_requested()) std::this_thread::sleep_for(5ms);
    stopped_at = ms_since(start);
    stop.request_stop();
  });
  const Result r = run(child({"tree-sleep"}), stop.get_token(), [&](std::string_view line) {
    family.see(line);
    if (line.starts_with("grandchild ")) ready = true;
  });
  const long long returned_at = ms_since(start);
  stopper.request_stop();
  stopper.join();

  REQUIRE(family.size() == 2);
  CHECK(r.exit.reason == Reason::cancelled);
  CHECK(returned_at - stopped_at < 2000);
  CHECK(family.gone_within(kSettleMs));
}

TEST_CASE("R5 a grandchild that holds stdout open cannot hang the call") {
  Watchdog dog("R5");
  Family family;
  const Result r = run(child({"tree-exit"}), {}, [&](std::string_view l) { family.see(l); });
  REQUIRE(r.lines.size() == 2);
  REQUIRE(family.size() >= 1);           // the child itself may be gone before it is opened
  CHECK(r.exit.reason == Reason::exited);
  CHECK(r.exit.code == 0);
  CHECK(r.ms_from_first_line < 4000);
  CHECK(family.gone_within(kSettleMs));
}

TEST_CASE("R6 idle limit ends a silent child") {
  Watchdog dog("R6 idle");
  Family family;
  ProcessSpec spec = child({"pid-sleep"});
  spec.idle_timeout = 300ms;
  const Result r = run(spec, {}, [&](std::string_view l) { family.see(l); });
  CHECK(r.exit.reason == Reason::idle_timeout);
  CHECK(r.ms >= 300);
  CHECK(r.ms < 8000);
  CHECK(family.gone_within(kSettleMs));
}

TEST_CASE("R6 total limit ends a chatty child") {
  Watchdog dog("R6 total");
  Family family;
  ProcessSpec spec = child({"chatty"});
  spec.total_timeout = 500ms;
  const Result r = run(spec, {}, [&](std::string_view l) { family.see(l); });
  CHECK(r.exit.reason == Reason::total_timeout);
  CHECK(r.ms >= 500);
  CHECK(r.ms < 8000);
  CHECK(family.gone_within(kSettleMs));
}

TEST_CASE("output on stdout or stderr resets the idle time") {
  Watchdog dog("idle reset");
  ProcessSpec spec = child({"chatty", "2500"});     // 1.2 s on each stream in turn
  spec.idle_timeout = 900ms;
  const Result r = run(spec);
  CHECK(r.exit.reason == Reason::exited);
  CHECK(r.ms >= 2500);
}

TEST_CASE("R7 a program that does not exist") {
  Watchdog dog("R7");
  ProcessSpec spec = child({});
  spec.exe = std::filesystem::path(NEXUS_FAKES) / "no_such_program.exe";
  const Result r = run(spec);
  CHECK(r.exit.reason == Reason::start_failed);
  CHECK_FALSE(r.exit.error.empty());
}

TEST_CASE("R8 exit code and stderr are reported") {
  Watchdog dog("R8");
  const Result r = run(child({"fail"}));
  CHECK(r.exit.reason == Reason::exited);
  CHECK(r.exit.code == 3);
  CHECK(r.exit.stderr_tail.find("something broke") != std::string::npos);
}

TEST_CASE("a child that closes stdin early is not an error") {
  Watchdog dog("early close");
  ProcessSpec spec = child({"ignore-stdin"});
  spec.stdin_text.assign(5 * 1024 * 1024, 'x');
  const Result r = run(spec);
  CHECK(r.exit.reason == Reason::exited);
  CHECK(r.exit.code == 0);
  CHECK(r.lines == std::vector<std::string>{"done"});
}

TEST_CASE("R9 eight children at once all see the end of stdin") {
  Watchdog dog("R9");
  std::barrier gate(8);
  std::vector<Result> results(8);
  {
    std::vector<std::jthread> threads;
    for (int i = 0; i < 8; ++i)
      threads.emplace_back([&, i] {
        ProcessSpec spec = child({"stdin"});
        spec.stdin_text = "text " + std::to_string(i);
        gate.arrive_and_wait();
        results[static_cast<std::size_t>(i)] = run(spec);
      });
  }
  for (int i = 0; i < 8; ++i) {
    const Result& r = results[static_cast<std::size_t>(i)];
    CHECK(r.exit.reason == Reason::exited);
    CHECK(r.lines == std::vector<std::string>{"got text " + std::to_string(i)});
  }
}

TEST_CASE("R9a eight starts at once, all stopped at once, leave no child") {
  Watchdog dog("R9a", 30s);
  // First while most still wait for their start, then with at least one child running.
  for (const bool wait_for_a_child : {false, true}) {
    CAPTURE(wait_for_a_child);
    std::barrier gate(9);
    std::atomic<bool> seen = false;
    std::stop_source stop;
    std::vector<Result> results(8);
    {
      std::vector<std::jthread> threads;
      for (int i = 0; i < 8; ++i)
        threads.emplace_back([&, i] {
          gate.arrive_and_wait();
          results[static_cast<std::size_t>(i)] =
              run(child({"pid-sleep"}), stop.get_token(), [&](std::string_view) { seen = true; });
        });
      gate.arrive_and_wait();
      const auto began = Clock::now();
      while (wait_for_a_child && !seen && ms_since(began) < 8000) std::this_thread::sleep_for(1ms);
      if (wait_for_a_child) {
        CHECK(seen);
        CHECK(living_children() > 0);    // so that the count of 0 below means something
      }
      stop.request_stop();
    }
    // These children sleep far longer than this test, so none can have ended by itself.
    for (const Result& r : results) CHECK(r.exit.reason == Reason::cancelled);
    const auto began = Clock::now();
    while (living_children() > 0 && ms_since(began) < kSettleMs) std::this_thread::sleep_for(5ms);
    CHECK(living_children() == 0);
  }
}

TEST_CASE("R9 a child inherits no handle but its own three pipes") {
  Watchdog dog("handle inheritance");
  SECURITY_ATTRIBUTES inheritable{sizeof inheritable, nullptr, TRUE};
  HANDLE read = nullptr, write = nullptr;
  REQUIRE(CreatePipe(&read, &write, &inheritable, 0));
  Family family;
  std::stop_source stop;
  bool peeked = true;
  DWORD error = 0;
  run(child({"pid-sleep"}), stop.get_token(), [&](std::string_view line) {
    family.see(line);
    // The child lives. If it held the write end too, the pipe would still be whole.
    CloseHandle(write);
    write = nullptr;
    DWORD available = 0;
    peeked = PeekNamedPipe(read, nullptr, 0, nullptr, &available, nullptr) != 0;
    error = GetLastError();
    stop.request_stop();
  });
  if (write) CloseHandle(write);
  CloseHandle(read);
  REQUIRE(family.size() == 1);
  CHECK_FALSE(peeked);
  CHECK(error == ERROR_BROKEN_PIPE);
}

// Not a test by itself: R10 starts this program again to run it, and kills it.
TEST_CASE("R10 host" * doctest::skip()) {
  const std::string file = variable("NEXUS_R10_FILE");
  if (file.empty()) return;
  run(child({"pid-sleep"}), {}, [&](std::string_view line) {
    std::ofstream(file + ".tmp") << line;
    std::filesystem::rename(file + ".tmp", file);
  });
}

TEST_CASE("R10 the child dies with the program that runs it") {
  Watchdog dog("R10");
  const auto file = std::filesystem::temp_directory_path() /
                    ("nexus-r10-" + std::to_string(GetCurrentProcessId()));
  std::filesystem::remove(file);
  std::wstring exe(32768, L'\0');
  exe.resize(GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size())));
  std::wstring command = L"\"" + exe + L"\" --no-skip \"--test-case=R10 host\"";
  SetEnvironmentVariableW(L"NEXUS_R10_FILE", file.c_str());
  STARTUPINFOW start{};
  start.cb = sizeof start;
  PROCESS_INFORMATION host{};
  const BOOL started = CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE,
                                      CREATE_NO_WINDOW, nullptr, nullptr, &start, &host);
  SetEnvironmentVariableW(L"NEXUS_R10_FILE", nullptr);
  REQUIRE(started);
  CloseHandle(host.hThread);

  Family family;
  const auto began = Clock::now();
  while (family.size() == 0 && ms_since(began) < 14'000 &&
         WaitForSingleObject(host.hProcess, 0) == WAIT_TIMEOUT) {
    if (std::filesystem::exists(file)) {
      std::string line;
      std::getline(std::ifstream(file), line);
      family.see(line);
    }
    std::this_thread::sleep_for(10ms);
  }
  const bool child_ran = family.size() == 1 && !family.gone_within(0);
  TerminateProcess(host.hProcess, 97);
  WaitForSingleObject(host.hProcess, 2000);
  CloseHandle(host.hProcess);
  std::error_code ignored;
  std::filesystem::remove(file, ignored);
  REQUIRE(child_ran);
  CHECK(family.gone_within(2000));
}

// ---- ProcessInput: duplex children (docs/design/nexus-live-workspace.md, process.h) ----

namespace {

ProcessSpec duplex(std::vector<std::string> args) {
  ProcessSpec spec;
  spec.exe = std::filesystem::path(NEXUS_FAKES) / "fake_duplex.exe";
  spec.args = std::move(args);
  spec.cwd = std::filesystem::temp_directory_path();
  spec.env = {{"SystemRoot", variable("SystemRoot")}};
  spec.total_timeout = 10s;
  return spec;
}

}  // namespace

TEST_CASE("ProcessInput bounds its queue to 1 MiB and refuses writes after close") {
  nexus::ProcessInput input;
  const std::string chunk(64 * 1024, 'x');
  int accepted = 0;
  while (accepted < 64 && input.write(chunk)) ++accepted;
  CHECK(accepted >= 1);
  CHECK(accepted < 64);
  input.close();
  CHECK_FALSE(input.write("more"));
}

TEST_CASE("a duplex child receives stdin_text first and queued JSONL in order") {
  Watchdog dog("duplex echo");
  ProcessSpec spec = duplex({"echo"});
  spec.stdin_text = "{\"first\":1}\n";
  nexus::ProcessInput input;
  std::stop_source stop;
  std::vector<std::string> lines;
  bool wrote = false;
  const ProcessExit exit = nexus::run_process(
      spec, stop.get_token(),
      [&](std::string_view line) {
        const std::string text(line);
        lines.push_back(text);
        if (text == "ready" && !wrote) {
          wrote = true;
          CHECK(input.write("{\"second\":2}\n"));
          CHECK(input.write("{\"third\":3}\n"));
          input.close();
        }
      },
      input);
  REQUIRE(exit.reason == Reason::exited);
  CHECK(exit.code == 0);
  CHECK(lines.size() == 4);
  if (lines.size() == 4) {
    CHECK(lines[0] == "ready");
    CHECK(lines[1] == "echo {\"first\":1}");
    CHECK(lines[2] == "echo {\"second\":2}");
    CHECK(lines[3] == "echo {\"third\":3}");
  }
  CHECK(exit.stderr_tail.find("err {\"second\":2}") != std::string::npos);
  CHECK(exit.stderr_tail.find("err {\"third\":3}") != std::string::npos);
}

TEST_CASE("explicit stop closes a duplex child and a grandchild holding stdout") {
  Watchdog dog("duplex tree");
  ProcessSpec spec = duplex({"tree"});
  nexus::ProcessInput input;
  std::stop_source stop;
  Family family;
  std::atomic<bool> seen{false};
  const auto began = Clock::now();
  std::jthread stopper([&](std::stop_token) {
    const auto until = Clock::now() + 3s;
    while (Clock::now() < until && !seen.load()) std::this_thread::sleep_for(10ms);
    stop.request_stop();
  });
  const ProcessExit exit = nexus::run_process(
      spec, stop.get_token(),
      [&](std::string_view line) {
        if (std::string_view(line).starts_with("grandchild ")) seen = true;
        family.see(line);
      },
      input);
  stopper.join();
  CHECK(exit.reason == Reason::cancelled);
  CHECK(ms_since(began) < 6000);
  REQUIRE(family.size() >= 1);
  CHECK(family.gone_within(2000));
}

// PR6 of docs/design/chat-markdown-chrome.md, section 6.2: while waiting() is true the
// idle timer restarts and the total limit moves by the time waited, and cancel still works.
TEST_CASE("PR6 a waiting request pauses idle and total limits, and cancel works during the wait") {
  {
    ProcessSpec spec = child({"sleep-split", "500", "50"});
    spec.idle_timeout = 250ms;
    spec.total_timeout = 5s;
    const auto start = Clock::now();
    spec.waiting = [start] { return Clock::now() - start < 600ms; };
    const Result r = run(spec);
    CHECK(r.exit.reason == Reason::exited);
  }
  {
    ProcessSpec spec = child({"sleep-split", "500", "50"});
    spec.idle_timeout = 5s;
    spec.total_timeout = 200ms;
    const auto start = Clock::now();
    spec.waiting = [start] { return Clock::now() - start < 600ms; };
    const Result r = run(spec);
    CHECK(r.exit.reason == Reason::exited);
  }
  {
    // After the answer the idle limit works again.
    ProcessSpec spec = child({"sleep-split", "400", "600"});
    spec.idle_timeout = 250ms;
    spec.total_timeout = 10s;
    const auto start = Clock::now();
    spec.waiting = [start] { return Clock::now() - start < 450ms; };
    const Result r = run(spec);
    CHECK(r.exit.reason == Reason::idle_timeout);
  }
  {
    // After the answer the total limit works again, moved by the time waited.
    ProcessSpec spec = child({"sleep-split", "400", "900"});
    spec.idle_timeout = 10s;
    spec.total_timeout = 400ms;
    const auto start = Clock::now();
    spec.waiting = [start] { return Clock::now() - start < 500ms; };
    const Result r = run(spec);
    CHECK(r.exit.reason == Reason::total_timeout);
    CHECK(r.ms >= 700);
    CHECK(r.ms < 1600);
  }
  {
    ProcessSpec spec = child({"sleep-split", "3000", "100"});
    spec.idle_timeout = 5s;
    spec.total_timeout = 10s;
    spec.waiting = [] { return true; };
    std::stop_source stop;
    std::jthread canceller([&stop] {
      std::this_thread::sleep_for(150ms);
      stop.request_stop();
    });
    const Result r = run(spec, stop.get_token());
    CHECK(r.exit.reason == Reason::cancelled);
    CHECK(r.ms < 2500);
  }
}
