# First-time setup

A person who starts The Nexus for the first time gets one screen that says which providers are ready,
what is missing, and exactly what to do about it. The app installs nothing and never sees a password or key.

## 1. When it opens

- `Config::setup_done` (JSON `setup_done`). `load_config`: no settings file: `false`. A settings file without
  the key, or with a value that is not a boolean: `true`, because that person already uses the app. A file that
  cannot be read: `true`, so the screen never covers that error. `Config::defaults()` has `false`.
  `save_config` always writes the key. The revision does not change.
- It opens at the start when `setup_done` is false, except in demo or screenshot mode.
- `--setup` opens it always, also with `--demo` and `--screenshot`. `AppArgs::setup`, default false.
- Settings has a button **Setup guide** that opens it. The Providers panel shows the same button while no provider is available.
- **Start using The Nexus** and **Skip for now** both save `setup_done = true`. If saving fails, the error is
  shown and the screen stays; a second press closes it anyway for this session.

## 2. Core contract

`src/core/nexus/config.h`:

```cpp
enum class ProviderProblem { none, off, settings, program_missing, key_missing };
struct ProviderStatus { /* existing fields, unchanged */ ProviderProblem problem = ProviderProblem::none; };  // last field
struct Config { /* existing fields */ bool setup_done = false; };                                             // last field
```

`discover_providers` sets `problem`: `off` when disabled; `program_missing` when no program was found, or the
configured `exe` does not exist or cannot be started; `key_missing` when the key variable has no value;
`settings` for every other reason; `none` when available. The reason texts do not change.

Discovery on Windows gets two more places, after all present ones, so nothing that is found today changes:
Claude in `<home>/.local/bin/claude.exe`, Codex in `<local_app_data>/Programs/OpenAI/Codex/bin/codex.exe`.
They are where the official installers put them. (macOS and Linux already search `~/.local/bin`.)

`src/core/nexus/setup.h`, new, with `src/core/setup.cpp`:

```cpp
enum class SignIn { unknown, checking, yes, no };
enum class SetupState { ready, checking, not_installed, signed_out, no_key, off, problem };
enum class SetupSystem { windows, macos, linux };
SetupSystem this_system();

struct SetupStep {
  std::string text;
  std::string command;                     // to copy; empty: none
};
struct SetupItem {
  std::string id, label;
  SetupState state = SetupState::checking;
  std::string detail;                      // one line
  std::vector<SetupStep> steps;            // what to do next; empty when ready, checking or off
  std::string url;                         // official help; empty: none
};

// Arguments of the CLI's own check. Empty when there is nothing to check (a provider with a key).
std::vector<std::string> sign_in_arguments(const ProviderConfig&);
SignIn read_sign_in(const ProcessExit&);   // exited with 0: yes; exited with 1: no; everything else: unknown

// `on_path`: the program can be started by its bare name in a new terminal.
SetupItem provider_setup(const ProviderConfig&, const ProviderStatus&, SignIn, bool on_path, SetupSystem);
SetupItem git_setup(bool found, SetupSystem);

// The lead to preselect: `wanted` if it is ready, else the first ready provider that does not use a key,
// else the first ready one, else `wanted`.
std::string setup_lead(const std::vector<SetupItem>&, const std::vector<ProviderConfig>&, std::string_view wanted);

// Checks every available provider on worker threads. One owner, one thread.
class SetupCheck {
 public:
  SetupCheck();
  ~SetupCheck();                           // cancels and waits; no child is alive after it
  void start(const Config&, const HostEnv&);   // looks for programs again; cancels an older check
  void poll();
  bool running() const;
  const std::vector<SetupItem>& providers() const;   // in the order of Config::providers
  const SetupItem& git() const;
};
```

`SetupCheck` uses `HostEnv::reload` when it is set, `discover_providers`, `child_environment` and
`run_process` with a total timeout of 20 s and a working directory that exists. Discovery touches the disk, so it also runs on a worker:
`start` returns at once and all items are `checking`. The output of a check may hold an email address:
it is never kept, logged or shown.

Sign-in arguments: Claude with its own login `auth status`; Codex `login status`; Antigravity `login --status`.

State, first match: problem `off`: off; `program_missing`: not_installed; `key_missing`: no_key; `settings`:
problem; then sign-in `no`: signed_out; `checking`: checking; else ready. With `unknown` the state is ready and the detail is
"Found. Could not check the sign-in.". A plain ready has the detail "Ready". `off`: "Turned off". `not_installed`,
`no_key` and `problem` show `ProviderStatus::reason`; `signed_out`: "Installed, but not signed in".

### Commands (verified against the official installers on 2026-12-29)

| Provider | Windows (PowerShell) | macOS and Linux | Sign in |
|---|---|---|---|
| Claude | `irm https://claude.ai/install.ps1 \| iex` | `curl -fsSL https://claude.ai/install.sh \| bash` | `claude auth login` |
| Codex | `irm https://chatgpt.com/codex/install.ps1 \| iex` | `curl -fsSL https://chatgpt.com/codex/install.sh \| sh` | `codex login` |
| Gemini | `irm https://antigravity.google/cli/install.ps1 \| iex` | `curl -fsSL https://antigravity.google/cli/install.sh \| bash` | `agy login` |

- `not_installed` has two steps, install and then sign in. A provider that has a key gets the install step of the Claude
  CLI, which it runs on, and then the key step. On Windows the install step of Claude and Codex adds that a copy
  installed with npm is not found, because The Nexus starts only .exe files.
- `signed_out` has one step. When `on_path` is false its command is the full path of the program:
  `& "C:\...\codex.exe" login` on Windows, `"/path/codex" login` elsewhere. In PowerShell double quotes, `` ` ``, `$` and
  `"` in the path are escaped with a backtick; in a POSIX shell the path goes in single quotes instead if it contains
  any character other than letters, digits, space, `/`, `.`, `_`, `-`, with `'` written as `'\''`.
- `no_key` has one step. Windows: `setx <NAME> "paste-your-key-here"`. macOS: `launchctl setenv <NAME> "paste-your-key-here"`,
  with the text that it lasts until the next restart. Linux: the text says to add `<NAME>=paste-your-key-here`
  (the command) to `~/.config/environment.d/nexus.conf` and to sign out of the desktop and in again. The text always says to replace the
  placeholder, and that The Nexus never saves the key.
- `problem` has one step: "Open Settings and correct this provider.", without a command.
- Urls: `https://code.claude.com/docs/en/setup`, `https://developers.openai.com/codex/cli`, `https://antigravity.google/docs`,
  DeepSeek `https://platform.deepseek.com/api_keys`. A provider with another id that has a key gets no url.
- Git: found: ready, "Ready". Missing: not_installed, "Optional. Needed for the Source Control panel.", with
  `winget install --id Git.Git -e` on Windows, `xcode-select --install` on macOS, and on Linux a text without a command.
  Id `git`, label `Git`, url `https://git-scm.com/downloads`.

## 3. The screen

A modal over the office, in the active theme, in the style of the present questions. At most 760 px wide (scaled) and never higher than the
window; the list scrolls, the title and the buttons do not.

- Title **Welcome to The Nexus**, then one sentence: the app runs the coding CLIs that you already have an account
  for, and one ready provider is enough.
- One row per provider: its mark, label, a state word with an icon (never colour alone), the detail, and a checkbox **Use** bound to
  `enabled`. Rows that need work show their numbered steps; each command is in a monospaced box with **Copy**
  ("Copied" for 2 s). Rows with a url have **Open guide**, which opens the browser. Only the https urls of
  this table are ever opened. A line above the steps says where commands go: "Paste commands into PowerShell." on Windows, "Paste commands into a terminal." elsewhere.
- Then **Tools** with the Git row, marked optional.
- **Lead**: a choice among the ready providers, preselected with `setup_lead` until the user picks one.
- Footer: **Check again** (disabled while checking) and **Start using The Nexus** if at least one provider is ready, otherwise
  **Skip for now**. While a provider is signed out and its Use is on, a line says: "<label> is not signed in, so its
  tasks would fail. Sign in, or turn off Use."
- Closing the screen saves `enabled`, `lead` and `setup_done` in one save, and refreshes the providers when something changed.
  It keeps every other setting. Unsaved edits in Settings must not undo or be undone by it.
- Coming back to the window after at least 2 s away checks again by itself, unless a check is running.
- It works with the keyboard alone. It counts as a modal for everything that asks `command_modal_active`, and it yields to the closing question.
- In demo mode nothing is started and nothing is saved: Claude ready, Codex signed out, Gemini not installed, DeepSeek no key, Git ready.

## 4. Done checks

1. New tests for section 1 (config and `--setup`) and section 2 pass on Windows, and the existing tests still pass.
2. `nexus.exe --demo --setup --screenshot` shows the screen without clipped text at 1600x900 and 960x600, in all three themes.
3. A start with an empty data folder opens it; a start with a settings file from before does not.
