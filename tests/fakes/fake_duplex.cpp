// Duplex child for ProcessInput tests. It speaks over both pipes at once, unlike fake_cli.
//
//   fake_duplex [echo]   writes "ready", then echoes each stdin line on stdout and notes it on
//                        stderr. Closing stdin ends it cleanly.
//   fake_duplex tree     starts a grandchild that holds stdout open, prints its pid, then sleeps.
//   fake_duplex sleep    sleeps until the job is torn down.
#include "fake_util.h"

#include <iostream>
#include <string>

int main(int argc, char** argv) {
  fake::binary_streams();
  const auto args = fake::arguments(argc, argv);
  const std::string mode = args.empty() ? "echo" : args[0];

  if (mode == "sleep") {
    fake::sleep_ms(fake::kMaxLifeMs);
    return 0;
  }
  if (mode == "tree") {
    const unsigned long grandchild = fake::spawn_self("sleep", true);
    fake::out("grandchild " + std::to_string(grandchild) + "\n");
    fake::sleep_ms(fake::kMaxLifeMs);
    return 0;
  }

  fake::out("ready\n");
  std::string line;
  while (std::getline(std::cin, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    fake::out("echo " + line + "\n");
    fake::err("err " + line + "\n");
  }
  return 0;
}
