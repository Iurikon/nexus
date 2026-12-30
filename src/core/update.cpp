#include <nexus/update.h>

#include <charconv>
#include <chrono>
#include <utility>

#include <nlohmann/json.hpp>

namespace nexus {
namespace {

UpdateStatus failed(std::string error) {
  return {UpdateState::failed, {}, {}, std::move(error)};
}

std::optional<Version> release_version(std::string_view body) {
  // The JSON lexer treats a literal NUL as EOF even when more bytes follow it.
  if (body.find('\0') != body.npos) return std::nullopt;
  try {
    const auto doc = nlohmann::json::parse(body, nullptr, false);
    const auto tag = doc.find("tag_name");
    if (tag != doc.end() && tag->is_string()) {
      const auto& text = tag->get_ref<const std::string&>();
      if (text.starts_with('v')) return parse_version(std::string_view(text).substr(1));
    }
  } catch (const nlohmann::json::exception&) {
    return std::nullopt;
  }
  return std::nullopt;
}

}  // namespace

std::optional<Version> parse_version(std::string_view text) {
  Version version{};
  for (std::size_t i = 0; i < version.size(); ++i) {
    const auto dot = text.find('.');
    if ((dot == text.npos) != (i == version.size() - 1)) return std::nullopt;
    const auto part = text.substr(0, dot);
    if (part.empty() || part.size() > 6 || (part.size() > 1 && part.front() == '0') ||
        part.front() < '0' || part.front() > '9') return std::nullopt;
    const auto end = part.data() + part.size();
    const auto [stop, error] = std::from_chars(part.data(), end, version[i]);
    if (error != std::errc{} || stop != end) return std::nullopt;
    if (dot != text.npos) text.remove_prefix(dot + 1);
  }
  return version;
}

std::string version_text(const Version& version) {
  return std::to_string(version[0]) + "." + std::to_string(version[1]) + "." +
         std::to_string(version[2]);
}

std::string release_page(const Version& version) {
  return "https://github.com/Iurikon/nexus/releases/tag/v" + version_text(version);
}

UpdateStatus read_update(std::string_view local_version, const HttpReply& reply) {
  switch (reply.status) {
    case 200: break;
    case 404: return failed("No release was found.");
    case 403:
    case 429: return failed("GitHub is limiting requests. Try again later.");
    case 0: return failed("Could not reach GitHub.");
    default: return failed("GitHub answered with error " + std::to_string(reply.status) + ".");
  }
  const auto latest = release_version(reply.body);
  if (!latest) return failed("GitHub sent an answer Nexus cannot read.");
  const Version local = parse_version(local_version).value_or(Version{});
  const UpdateState state = local == Version{} ? UpdateState::local_build :
                            *latest > local ? UpdateState::available : UpdateState::current;
  return {state, version_text(*latest), release_page(*latest), {}};
}

UpdateCheck::UpdateCheck(std::string local_version, UpdateFetch fetch)
    : local_version_(std::move(local_version)), fetch_(std::move(fetch)) {}

UpdateCheck::~UpdateCheck() = default;

void UpdateCheck::start() {
  if (status_.state == UpdateState::checking) return;
  status_ = {UpdateState::checking, {}, {}, {}};
  std::packaged_task<UpdateStatus(std::stop_token)> task([this](std::stop_token stop) {
    HttpReply reply;
    try {
      reply = fetch_(stop);
    } catch (...) {
      // A failing fetch is treated the same as a failed connection.
    }
    return read_update(local_version_, reply);
  });
  result_ = task.get_future();
  worker_ = std::jthread(std::move(task));
}

void UpdateCheck::poll() {
  if (result_.valid() && result_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
    status_ = result_.get();
  }
}

const UpdateStatus& UpdateCheck::status() const { return status_; }

}  // namespace nexus
