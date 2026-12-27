// Child process for tests/test_process.cpp. The first argument picks what it does.
#include "fake_util.h"

namespace {

constexpr int kLines = 5120;             // of 1024 bytes each: 5 MB
constexpr std::size_t kLineBytes = 1024;

std::string numbered_line(char tag, int i) {
  std::string line = tag + std::to_string(i) + ":";
  line.resize(kLineBytes - 1, tag);
  line += '\n';
  return line;
}

// FNV-1a, so that the test can tell that every byte of stdin arrived in order.
unsigned long long hash(std::string_view s) {
  unsigned long long h = 14695981039346656037ull;
  for (const unsigned char c : s) h = (h ^ c) * 1099511628211ull;
  return h;
}

void print_pids(unsigned long grandchild) {
  fake::out("child " + std::to_string(fake::pid()) + "\n");
  if (grandchild) fake::out("grandchild " + std::to_string(grandchild) + "\n");
}

}  // namespace

int main(int argc, char** argv) {
  fake::binary_streams();
  const auto args = fake::arguments(argc, argv);
  const std::string mode = args.empty() ? "" : args[0];

  if (mode == "args") {
    for (std::size_t i = 1; i < args.size(); ++i) fake::out("[" + args[i] + "]\n");
    return 0;
  }
  if (mode == "flood") {                 // both outputs first, stdin last
    std::string out, err;
    for (int i = 0; i < kLines; ++i) {
      out += numbered_line('o', i);
      err += numbered_line('e', i);
    }
    fake::out(out);
    fake::err(err);
    const std::string in = fake::read_stdin();
    fake::out("stdin " + std::to_string(in.size()) + " " + std::to_string(hash(in)) + "\n");
    return 0;
  }
  if (mode == "split") {
    for (const std::string_view piece : {"a\xC4", "\x8D" "b\r", "\nsecond\n\n\r\nla", "st"}) {
      fake::out(piece);
      fake::sleep_ms(60);
    }
    return 0;
  }
  if (mode == "broken-utf8") {
    fake::out("a\xFF" "b\n");
    return 0;
  }
  if (mode == "raw-bytes") {
    fake::out(std::string_view("a\r\n\n\0b", 6));
    return 0;
  }
  if (mode == "long-line") {
    fake::out("before\n" + std::string(1024 * 1024, 'k') + "\n");
    fake::out(std::string(16 * 1024 * 1024 + 16, 'x') + "\nafter\n");
    return 0;
  }
  if (mode == "sleep") {
    fake::sleep_ms(fake::kMaxLifeMs);
    return 0;
  }
  if (mode == "pid-sleep") {
    print_pids(0);
    fake::sleep_ms(fake::kMaxLifeMs);
    return 0;
  }
  if (mode == "tree-sleep") {
    print_pids(fake::spawn_self("sleep", false));
    fake::sleep_ms(fake::kMaxLifeMs);
    return 0;
  }
  if (mode == "tree-setsid") {
    print_pids(fake::spawn_self("sleep", false, true));
    fake::sleep_ms(fake::kMaxLifeMs);
    return 0;
  }
  if (mode == "tree-exit") {
    print_pids(fake::spawn_self("sleep", true));
    return 0;
  }
  if (mode == "chatty") {                // chatty <ms>: a line every 50 ms, 1.2 s on stdout, then 1.2 s on stderr
    print_pids(0);
    const unsigned long total = args.size() > 1 ? std::stoul(args[1]) : fake::kMaxLifeMs;
    const auto start = fake::ticks_ms();
    for (int i = 0; fake::ticks_ms() - start < total; ++i) {
      (i / 24) % 2 ? fake::err("tick\n") : fake::out("tick\n");
      fake::sleep_ms(50);
    }
    return 0;
  }
  if (mode == "sleep-split") {           // sleep-split <first_ms> <second_ms>: start, pause, mid, pause, done
    const unsigned long first = args.size() > 1 ? std::stoul(args[1]) : 300;
    const unsigned long second = args.size() > 2 ? std::stoul(args[2]) : 300;
    fake::out("start\n");
    fake::sleep_ms(first);
    fake::out("mid\n");
    fake::sleep_ms(second);
    fake::out("done\n");
    return 0;
  }
  if (mode == "fail") {
    fake::err("first problem\nsomething broke\n");
    return 3;
  }
  if (mode == "stdin") {
    const std::string in = fake::read_stdin();
    fake::out("got " + in + "\n");
    return 0;
  }
  if (mode == "ignore-stdin") {
    fake::close_stdin();
    fake::sleep_ms(100);
    fake::out("done\n");
    return 0;
  }
  if (mode == "where") {                 // working folder, then every variable
    fake::out("cwd " + fake::current_directory() + "\n");
    for (const auto& [name, value] : fake::environment()) fake::out(name + "=" + value + "\n");
    return 0;
  }
  fake::err("unknown mode\n");
  return 99;
}
