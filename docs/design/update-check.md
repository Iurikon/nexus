# Update check and version number

Nexus tells the user when a newer release is on GitHub. It never downloads or installs anything:
the user gets a button that opens the release page in the browser.

## 1. Rules

- Source: `https://api.github.com/repos/Iurikon/nexus/releases/latest`. GitHub leaves drafts and
  prereleases out of it.
- Only `tag_name` is read from the answer. It must be exactly `vMAJOR.MINOR.PATCH`, without leading
  zeros. The page that opens is built from the parsed numbers,
  `https://github.com/Iurikon/nexus/releases/tag/v<version>`, never from a URL in the answer.
- Versions compare as numbers: 0.0.10 is newer than 0.0.9.
- `0.0.0` is a local build. It has no place in the order of releases, so it is never told that it
  is out of date, and it does not check at launch. The button still shows the latest release.
- At launch a release build checks once, in the background. Failure at launch is silent.
- No check in demo or screenshot mode, and none in tests: they pass their own `fetch`.
- The request carries no user data: `User-Agent: Nexus/1`, `Accept: application/vnd.github+json`.

## 2. Core

`src/core/nexus/update.h`, `src/core/update.cpp`:

```cpp
#pragma once
#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

#include <nexus/cli_runner.h>   // HttpReply

namespace nexus {

using Version = std::array<int, 3>;
std::optional<Version> parse_version(std::string_view);      // "1.2.3", nothing else; up to 6 digits a part
std::string version_text(const Version&);                    // "1.2.3"
std::string release_page(const Version&);                    // section 1

enum class UpdateState { idle, checking, current, available, local_build, failed };
struct UpdateStatus {
  UpdateState state = UpdateState::idle;
  std::string latest;                      // "0.0.5" in current, available and local_build
  std::string url;                         // its page, with latest
  std::string error;                       // failed only
};

// Pure: what an answer means for this version.
UpdateStatus read_update(std::string_view local_version, const HttpReply&);

using UpdateFetch = std::function<HttpReply(std::stop_token)>;
HttpReply fetch_latest_release(std::stop_token);             // the real one

// One owner. Only poll publishes the result.
class UpdateCheck {
 public:
  explicit UpdateCheck(std::string local_version, UpdateFetch = fetch_latest_release);
  ~UpdateCheck();                          // cancels and waits
  void start();                            // nothing while checking
  void poll();
  const UpdateStatus& status() const;
};
}
```

`read_update`:

| Answer | Result |
|---|---|
| 200, valid tag, local `0.0.0` | `local_build`, with latest and url |
| 200, valid tag newer than local | `available`, with latest and url |
| 200, valid tag equal to or older than local | `current`, with latest and url |
| 200, not JSON, no `tag_name`, not a string, or not a valid tag | `failed`, `GitHub sent an answer Nexus cannot read.` |
| 404 | `failed`, `No release was found.` |
| 403 or 429 | `failed`, `GitHub is limiting requests. Try again later.` |
| status 0 | `failed`, `Could not reach GitHub.` |
| any other | `failed`, `GitHub answered with error <status>.` |
| local version is not a version | treated as `0.0.0` |

- `start()` sets `checking` at once and clears the earlier result. A `fetch` that throws gives the
  result of status 0. Broken UTF-8 or deeply odd JSON never throws out of `read_update`.
- The destructor asks the fetch to stop and joins its thread.

HTTP: `src/core/https.h` and its two adapters serve one fixed address now. Move the transfer into one
shared function per platform and keep two thin, fixed callers: `deepseek_http_get`, with every guard
it has today (exact URL, valid key, no redirect, no proxy, its size limit), and
`fetch_latest_release`, fixed address, no authorization, no redirect, limit 256 KiB, 10 s. No caller
may pass an arbitrary address. The DeepSeek key must not be able to reach the other host.

## 3. App

- **Version number:** at the right end of the menu bar of the main window, small dim text `v0.0.4`,
  or `dev` for a local build, with the tooltip `Nexus 0.0.4` / `Local development build`. No border,
  no icon. A click brings the Settings panel to the front. Office tabs must not run under it: they
  give up its width first. If the bar has no room left for it, it is not drawn.
- **Update available:** the same place shows `Update 0.0.5` in cyan, with a hover state. A click
  opens a small popup below it: `Nexus 0.0.5 is available`, `You have 0.0.4.`, and the buttons
  `Open download page` and `Later`. `Later` puts the plain version number back until the next start
  of Nexus or the next check by hand. Nothing opens by itself and nothing takes the focus.
- **Settings:** the section `WINDOW` keeps `Reset panel layout`. After it comes a new last section
  `ABOUT` with the version line (`Version 0.0.4` or `Development build`), the button
  `Check for updates` (disabled and reading `Checking...` during a check), and one line of result:

| State | Line |
|---|---|
| idle | nothing |
| current | `You have the latest version.` |
| available | `Nexus 0.0.5 is available.` and the button `Open download page` |
| local_build | `The latest release is 0.0.5. This is a development build.` and the button `Open download page` |
| failed | the error, in the error colour |

  A failed check at launch shows nothing here either, until the user checks by hand.
- `Panels` owns one `UpdateCheck` for all offices. `Panels::update()` polls it, so it also works
  while minimized. It starts the launch check in its first `update()`, on the rules of section 1.
- `--update` is a screenshot helper like `--setup`: only together with `--demo`, it shows version
  0.0.4 with 0.0.5 available and makes no request. Follow how `--setup` is parsed, documented and tested.
- Text follows the existing helpers and palette of all three themes.
