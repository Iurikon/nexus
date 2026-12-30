// The HTTPS adapters each support these two fixed endpoints.
#pragma once
#include <cstddef>
#include <stop_token>
#include <string_view>

#include <nexus/cli_runner.h>
#include <nexus/update.h>

namespace nexus {

inline constexpr std::string_view balance_url = "https://api.deepseek.com/user/balance";
inline constexpr std::size_t balance_limit = 64 * 1024;
inline constexpr std::size_t release_limit = 256 * 1024;

HttpReply deepseek_http_get(std::string_view url, std::string_view bearer, std::stop_token);

}  // namespace nexus
