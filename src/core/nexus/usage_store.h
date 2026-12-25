#pragma once
#include <nexus/config.h>
#include <nexus/provider_usage.h>

namespace nexus {

std::vector<AccountTelemetry> load_account_usage(const HostEnv&, const Config&,
                                                 std::int64_t now_ms);
bool save_account_usage(const HostEnv&, const Config&, const std::vector<AccountTelemetry>&);

}
