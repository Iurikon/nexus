#include <nexus/provider_order.h>

#include <algorithm>

namespace nexus {
namespace {
int preference(std::string_view id) {
  if (id == "codex") return 0;
  if (id == "gemini") return 1;
  if (id == "claude") return 2;
  if (id == "deepseek") return 4;
  return 3;
}
}  // namespace

std::vector<std::string> fallback_providers(const std::vector<ProviderStatus>& providers,
                                            const std::set<std::string>& out,
                                            std::string_view from, bool lead) {
  std::vector<std::string> result;
  for (const auto& provider : providers) {
    if (provider.available && provider.id != from && !out.contains(provider.id) &&
        (!lead || provider.id != "deepseek")) result.push_back(provider.id);
  }
  std::stable_sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
    return preference(a) < preference(b);
  });
  return result;
}

std::string no_lead_text(const std::vector<ProviderStatus>& providers, const std::set<std::string>& out) {
  const auto deepseek = std::ranges::find(providers, "deepseek", &ProviderStatus::id);
  if (deepseek != providers.end() && deepseek->available && !out.contains(deepseek->id))
    return "No provider is available to lead. DeepSeek does not take over on its own; choose it as the lead to go on with it.";
  return "No provider is available";
}
}  // namespace nexus
