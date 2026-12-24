// Duplex child for ProcessInput tests. It speaks over both pipes at once, unlike fake_cli.
//
//   fake_duplex [echo]   writes "ready", then echoes each stdin line on stdout and notes it on
//                        stderr. Closing stdin ends it cleanly.
//   fake_duplex tree     starts a grandchild that holds stdout open, prints its pid, then sleeps.
//   fake_duplex sleep    sleeps until the job is torn down.
#include "fake_util.h"

#include <iostream>
#include <string>

namespace {

DWORD start_grandchild(const wchar_t* mode) {
  std::wstring exe(32768, L'\0');
  exe.resize(GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size())));
  std::wstring command = L"\"" + exe + L"\" " + mode;
  STARTUPINFOW start{};
  start.cb = sizeof start;
  start.dwFlags = STARTF_USESTDHANDLES;
  start.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  start.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
  start.hStdError = GetStdHandle(STD_ERROR_HANDLE);
  for (HANDLE handle : {start.hStdInput, start.hStdOutput, start.hStdError})
    if (handle && handle != INVALID_HANDLE_VALUE)
      SetHandleInformation(handle, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
  PROCESS_INFORMATION info{};
  if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                      nullptr, nullptr, &start, &info))
    return 0;
  CloseHandle(info.hThread);
  CloseHandle(info.hProcess);
  return info.dwProcessId;
}

}  // namespace

int main() {
  fake::binary_streams();
  const auto args = fake::arguments();
  const std::string mode = args.empty() ? "echo" : args[0];

  if (mode == "sleep") {
    Sleep(fake::kMaxLifeMs);
    return 0;
  }
  if (mode == "tree") {
    const DWORD grandchild = start_grandchild(L"sleep");
    fake::out("grandchild " + std::to_string(grandchild) + "\n");
    Sleep(fake::kMaxLifeMs);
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
