#include "https.h"

#include <algorithm>
#include <chrono>

#include "text_util.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")

namespace nexus {
namespace {

class InternetHandle {
 public:
  explicit InternetHandle(HINTERNET value) : value(value) {}
  ~InternetHandle() { if (value) WinHttpCloseHandle(value); }
  InternetHandle(const InternetHandle&) = delete;
  InternetHandle& operator=(const InternetHandle&) = delete;
  HINTERNET value;
};

struct HttpOperation {
  HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  HANDLE closed = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  HANDLE cancelled = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  DWORD status = 0;
  DWORD bytes = 0;

  ~HttpOperation() {
    if (ready) CloseHandle(ready);
    if (closed) CloseHandle(closed);
    if (cancelled) CloseHandle(cancelled);
  }

  static void CALLBACK notify(HINTERNET, DWORD_PTR context, DWORD status, void*, DWORD size) {
    if (context == 0) return;
    auto& operation = *reinterpret_cast<HttpOperation*>(context);
    if (status == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING) {
      SetEvent(operation.closed);
      return;
    }
    operation.status = status;
    operation.bytes = size;
    SetEvent(operation.ready);
  }
};

enum class Endpoint { balance, latest_release };

HttpReply https_get(Endpoint endpoint, std::string_view bearer, std::stop_token stop) {
  using namespace std::chrono;
  const bool balance = endpoint == Endpoint::balance;
  const wchar_t* const host = balance ? L"api.deepseek.com" : L"api.github.com";
  const wchar_t* const path = balance ? L"/user/balance" : L"/repos/Iurikon/nexus/releases/latest";
  const std::size_t limit = balance ? balance_limit : release_limit;
  const auto until = steady_clock::now() + seconds(10);
  InternetHandle session(WinHttpOpen(L"Nexus/1", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                      nullptr, nullptr, WINHTTP_FLAG_ASYNC));
  if (!session.value) return {};
  InternetHandle connection(WinHttpConnect(session.value, host,
                                              INTERNET_DEFAULT_HTTPS_PORT, 0));
  if (!connection.value) return {};

  HttpOperation operation;
  auto context = reinterpret_cast<DWORD_PTR>(&operation);
  if (!operation.ready || !operation.closed || !operation.cancelled || stop.stop_requested()) return {};
  char buffer[8192];
  const std::wstring headers = balance ? L"Authorization: Bearer " + wide_from_utf8(bearer)
                                       : L"Accept: application/vnd.github+json";
  const std::stop_callback cancel(stop, [&] { SetEvent(operation.cancelled); });
  InternetHandle request(WinHttpOpenRequest(connection.value, L"GET", path,
                                             nullptr, nullptr, nullptr, WINHTTP_FLAG_SECURE));
  if (!request.value) return {};
  DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
  if (!WinHttpSetOption(request.value, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects)) ||
      !WinHttpSetOption(request.value, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context)))
    return {};
  DWORD disabled = WINHTTP_DISABLE_AUTHENTICATION | WINHTTP_DISABLE_COOKIES;
  if (!balance && !WinHttpSetOption(request.value, WINHTTP_OPTION_DISABLE_FEATURE,
                                    &disabled, sizeof(disabled))) return {};
  if (WinHttpSetStatusCallback(request.value, HttpOperation::notify,
                               WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES,
                               0) == WINHTTP_INVALID_STATUS_CALLBACK) return {};
  struct CloseRequest {
    InternetHandle& request;
    HANDLE closed;
    ~CloseRequest() {
      WinHttpCloseHandle(request.value);
      request.value = nullptr;
      // The final callback releases the context and pending read buffer.
      WaitForSingleObject(closed, INFINITE);
    }
  } close{request, operation.closed};
  const auto wait = [&](BOOL started, DWORD expected) {
    if (!started && GetLastError() != ERROR_IO_PENDING) return false;
    const auto remaining = ceil<milliseconds>(until - steady_clock::now()).count();
    if (remaining <= 0) return false;
    const HANDLE events[]{operation.cancelled, operation.ready};
    return WaitForMultipleObjects(2, events, FALSE, static_cast<DWORD>(remaining)) ==
               WAIT_OBJECT_0 + 1 && operation.status == expected;
  };
  if (!wait(WinHttpSendRequest(request.value, headers.c_str(),
                               static_cast<DWORD>(headers.size()), nullptr, 0, 0, context),
            WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE) ||
      !wait(WinHttpReceiveResponse(request.value, nullptr), WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE))
    return {};
  DWORD status = 0, size = sizeof(status);
  if (!WinHttpQueryHeaders(request.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                           nullptr, &status, &size, nullptr)) return {};
  HttpReply result{static_cast<int>(status), {}};
  if (status != 200) return result;
  do {
    if (!wait(WinHttpReadData(request.value, buffer, sizeof(buffer), nullptr),
              WINHTTP_CALLBACK_STATUS_READ_COMPLETE) ||
        operation.bytes > limit - result.body.size()) return {};
    result.body.append(buffer, operation.bytes);
  } while (operation.bytes != 0);
  return result;
}

}  // namespace

HttpReply deepseek_http_get(std::string_view url, std::string_view bearer, std::stop_token stop) {
  if (url != balance_url || bearer.empty() ||
      std::ranges::any_of(bearer, [](unsigned char ch) { return ch <= 32 || ch >= 127; }))
    return {};
  return https_get(Endpoint::balance, bearer, stop);
}

HttpReply fetch_latest_release(std::stop_token stop) {
  return https_get(Endpoint::latest_release, {}, stop);
}

}  // namespace nexus
