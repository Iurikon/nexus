#pragma once
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include <nexus/config.h>

namespace nexus {

std::vector<std::string> fallback_providers(const std::vector<ProviderStatus>&,
                                            const std::set<std::string>& out,
                                            std::string_view from, bool lead);
std::string no_lead_text(const std::vector<ProviderStatus>&, const std::set<std::string>& out);

}  // namespace nexus
