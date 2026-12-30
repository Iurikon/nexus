#include "https.h"

#include <curl/curl.h>

#include <algorithm>
#include <memory>
#include <string>
#include <utility>

namespace nexus {
namespace {

struct Body {
  std::size_t limit;
  std::string text;
  bool too_long = false;
};

std::size_t receive(char* bytes, std::size_t size, std::size_t count, void* target) {
  auto& body = *static_cast<Body*>(target);
  const std::size_t length = size * count;
  if (length > body.limit - body.text.size()) {
    body.too_long = true;
    return 0;   // ends the transfer
  }
  try {
    body.text.append(bytes, length);
  } catch (...) {
    return 0;
  }
  return length;
}

enum class Endpoint { balance, latest_release };

HttpReply https_get(Endpoint endpoint, std::string_view bearer, std::stop_token stop) {
  static const bool ready = curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
  if (!ready || stop.stop_requested()) return {};
  const bool balance = endpoint == Endpoint::balance;
  Body body{balance ? balance_limit : release_limit, {}};
  const char* const address = balance ? balance_url.data()
                                     : "https://api.github.com/repos/Iurikon/nexus/releases/latest";
  const std::string header = balance ? "Authorization: Bearer " + std::string(bearer)
                                     : "Accept: application/vnd.github+json";
  const std::unique_ptr<curl_slist, void (*)(curl_slist*)> headers(
      curl_slist_append(nullptr, header.c_str()), curl_slist_free_all);
  const std::unique_ptr<CURL, void (*)(CURL*)> request(curl_easy_init(), curl_easy_cleanup);
  const std::unique_ptr<CURLM, void (*)(CURLM*)> multi(curl_multi_init(),
                                                       [](CURLM* all) { curl_multi_cleanup(all); });
  if (!headers || !request || !multi) return {};
  const auto set = [&](CURLoption option, auto value) {
    return curl_easy_setopt(request.get(), option, value) == CURLE_OK;
  };
  // Every one of them must be accepted: a missing one could show the key to others.
  if (!set(CURLOPT_URL, address) ||
#if LIBCURL_VERSION_NUM >= 0x075500
      !set(CURLOPT_PROTOCOLS_STR, "https") ||
#else
      !set(CURLOPT_PROTOCOLS, static_cast<long>(CURLPROTO_HTTPS)) ||
#endif
      !set(CURLOPT_FOLLOWLOCATION, 0L) || !set(CURLOPT_PROXY, "") ||
      !set(CURLOPT_SSL_VERIFYPEER, 1L) || !set(CURLOPT_SSL_VERIFYHOST, 2L) ||
      !set(CURLOPT_HTTPHEADER, headers.get()) || !set(CURLOPT_HTTPGET, 1L) ||
      !set(CURLOPT_USERAGENT, "Nexus/1") || !set(CURLOPT_NOSIGNAL, 1L) ||
      !set(CURLOPT_VERBOSE, 0L) || !set(CURLOPT_TIMEOUT_MS, 10'000L) ||
      !set(CURLOPT_WRITEFUNCTION, &receive) || !set(CURLOPT_WRITEDATA, static_cast<void*>(&body)))
    return {};
#if LIBCURL_VERSION_NUM >= 0x075700
  set(CURLOPT_QUICK_EXIT, 1L);   // does not wait for a name lookup that was given up
#endif
  if (curl_multi_add_handle(multi.get(), request.get()) != CURLM_OK) return {};
  struct Remove {
    CURLM* multi;
    CURL* request;
    ~Remove() { curl_multi_remove_handle(multi, request); }
  } remove{multi.get(), request.get()};
  const std::stop_callback cancel(stop, [&] { curl_multi_wakeup(multi.get()); });

  for (int running = 1; running != 0;) {
    if (stop.stop_requested() || curl_multi_perform(multi.get(), &running) != CURLM_OK) return {};
    if (running != 0 && curl_multi_poll(multi.get(), nullptr, 0, 1000, nullptr) != CURLM_OK) return {};
  }
  int left = 0;
  const CURLMsg* const done = curl_multi_info_read(multi.get(), &left);
  long status = 0;
  if (stop.stop_requested() || !done || done->msg != CURLMSG_DONE ||
      curl_easy_getinfo(request.get(), CURLINFO_RESPONSE_CODE, &status) != CURLE_OK || status == 0)
    return {};
  // Windows does not read the body of an error either.
  if (status != 200) return {static_cast<int>(status), {}};
  if (done->data.result != CURLE_OK || body.too_long) return {};
  return {200, std::move(body.text)};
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
