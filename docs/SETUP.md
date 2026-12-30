# Setup guide

The Nexus runs external coding CLIs that you already have an account for. You only need one ready provider to start, and you can install or enable others whenever you like.

The setup screen shows what is ready and gives you each command to copy. This page has the same steps with more detail.

A release build asks GitHub at launch whether a newer version exists.

![The setup screen listing each provider, its state and the commands to run](images/setup.png)

On Windows, paste the commands below into PowerShell (open the Start menu and type `PowerShell`). On macOS and Linux, paste them into Terminal.

## What you need

| Tool | What for | Required or optional | Account |
| --- | --- | --- | --- |
| Claude CLI (`claude`) | Runs Claude agents, and also runs DeepSeek | Optional (at least one provider required) | Claude account ([official setup page](https://code.claude.com/docs/en/setup)) |
| Codex CLI (`codex`) | Runs Codex agents | Optional (at least one provider required) | OpenAI account ([official CLI page](https://developers.openai.com/codex/cli)) |
| Antigravity CLI (`agy`) | Runs Gemini agents | Optional (at least one provider required) | Google account ([official docs](https://antigravity.google/docs)) |
| DeepSeek API key (`DEEPSEEK_API_KEY`) | Runs DeepSeek agents through the Claude CLI | Optional | DeepSeek account ([API keys page](https://platform.deepseek.com/api_keys)) |
| Git (`git`) | Enables the Source Control panel | Optional | None required locally ([downloads](https://git-scm.com/downloads)) |

Check each provider's official page for current account and plan requirements.

## Claude

Official page: [code.claude.com/docs/en/setup](https://code.claude.com/docs/en/setup)

### Windows (PowerShell)

Install:

```powershell
irm https://claude.ai/install.ps1 | iex
```

Do not install Claude with `npm` on Windows: The Nexus starts only `.exe` files and will not detect an npm wrapper.

Sign in:

```powershell
claude auth login
```

Check:

```powershell
claude auth status
```

### macOS and Linux

Install:

```bash
curl -fsSL https://claude.ai/install.sh | bash
```

Sign in:

```bash
claude auth login
```

Check:

```bash
claude auth status
```

## Codex

Official page: [developers.openai.com/codex/cli](https://developers.openai.com/codex/cli)

### Windows (PowerShell)

Install:

```powershell
irm https://chatgpt.com/codex/install.ps1 | iex
```

Do not install Codex with `npm` on Windows: The Nexus starts only `.exe` files and will not detect an npm wrapper.

Sign in:

```powershell
codex login
```

Check:

```powershell
codex login status
```

### macOS and Linux

Install:

```bash
curl -fsSL https://chatgpt.com/codex/install.sh | sh
```

Sign in:

```bash
codex login
```

Check:

```bash
codex login status
```

## Gemini (Antigravity CLI)

Official page: [antigravity.google/docs](https://antigravity.google/docs)

### Windows (PowerShell)

Install:

```powershell
irm https://antigravity.google/cli/install.ps1 | iex
```

Sign in:

```powershell
agy login
```

Check:

```powershell
agy login --status
```

### macOS and Linux

Install:

```bash
curl -fsSL https://antigravity.google/cli/install.sh | bash
```

Sign in:

```bash
agy login
```

Check:

```bash
agy login --status
```

## DeepSeek

Official page: [platform.deepseek.com/api_keys](https://platform.deepseek.com/api_keys)

DeepSeek runs through the Claude CLI using DeepSeek's Anthropic-compatible endpoint (`https://api.deepseek.com/anthropic`) and the model `deepseek-flash`. Install the Claude CLI first using the install command in the Claude section above (you do not need to sign in to a Claude account if you only want DeepSeek).

Then create an API key on the DeepSeek page and set the `DEEPSEEK_API_KEY` environment variable, replacing `paste-your-key-here` with your real key. The Nexus reads the key from your environment and never saves it to `config.json`.

### Windows (PowerShell)

```powershell
setx DEEPSEEK_API_KEY "paste-your-key-here"
```

### macOS

Apps opened from Finder do not inherit shell variables from `.zshrc`. To make the key available to `Nexus.app` launched from Finder (lasts until your next restart):

```bash
launchctl setenv DEEPSEEK_API_KEY "paste-your-key-here"
```

Alternatively, export `DEEPSEEK_API_KEY` in a terminal and launch the app from that same terminal:

```bash
/Applications/Nexus.app/Contents/MacOS/nexus
```

### Linux

Add this line to `~/.config/environment.d/nexus.conf`:

```text
DEEPSEEK_API_KEY=paste-your-key-here
```

Then sign out of your desktop session and sign in again so graphical apps see the variable. Alternatively, export `DEEPSEEK_API_KEY` in a terminal and start `nexus` from there.

## Git (optional)

Official page: [git-scm.com/downloads](https://git-scm.com/downloads)

Git is optional and is only needed for the Source Control panel.

- Windows (PowerShell):
  ```powershell
  winget install --id Git.Git -e
  ```
- macOS (Terminal):
  ```bash
  xcode-select --install
  ```
- Linux: install `git` with your package manager (for example `sudo apt install git`, `sudo dnf install git`, or `sudo pacman -S git`).

## Check again

When you start The Nexus for the first time, the setup screen opens automatically. You can reopen it anytime from **Settings > Setup guide**, or from the **Providers** panel while no provider is available.

After installing a CLI, signing in or setting `DEEPSEEK_API_KEY`:

1. Click **Check again** in the setup screen (switching back to the Nexus window after at least two seconds also checks automatically).
2. If a provider is installed and its **Use** box is checked, make sure it shows **Ready** rather than signed out; otherwise tasks assigned to it will fail. Either sign in or uncheck **Use**.
3. Choose a ready provider under **Lead** and click **Start using The Nexus**.

Once you are in the main window, you can click **Refresh** in the **Providers** panel to rescan installed tools, keys and usage without restarting the app.

## Troubleshooting

| Problem | What to do |
| --- | --- |
| CLI not found after installing | Click **Check again** in the setup screen (or **Refresh** in the Providers panel) so The Nexus reloads `PATH` and checks standard install folders. On Windows it checks `PATH`, `%USERPROFILE%\.local\bin\claude.exe`, `%LOCALAPPDATA%\Programs\OpenAI\Codex\bin\codex.exe`, `%LOCALAPPDATA%\OpenAI\Codex\bin`, `%LOCALAPPDATA%\agy\bin` and the VS Code extension folder. On macOS and Linux it also checks `~/.local/bin`, `/usr/local/bin` and (on macOS) `/opt/homebrew/bin`. If the binary is somewhere else, open **Settings**, set its full path for that provider, and save. |
| Installed with npm on Windows | On Windows, The Nexus starts only `.exe` files and ignores `.cmd` and `.ps1` shims from `npm install -g`. Install the native Windows build with the PowerShell command for Claude or Codex above. |
| Signed in, but tasks still fail | Run `claude auth status`, `codex login status`, or `agy login --status` in a terminal to confirm the CLI itself reports a working login. If the CLI is not on `PATH` (for example, inside a VS Code extension folder), run it using the full path shown in the setup screen. If the status fails or your session expired, run the sign-in command again and check your account status on the provider's official page. |
| Windows SmartScreen says "Windows protected your PC" | `nexus.exe` is not code-signed. Click **More info**, then click **Run anyway**. You can check the zip hash against `SHA256SUMS.txt` on the release page with `Get-FileHash -Algorithm SHA256 nexus-windows-x64.zip`. |
| macOS Gatekeeper blocks `Nexus.app` | `Nexus.app` is signed ad hoc and not notarized. Try opening it once, then go to **System Settings > Privacy & Security**, scroll to the Security section, and click **Open Anyway** next to Nexus. You can check the zip hash against `SHA256SUMS.txt` with `shasum -a 256 nexus-macos-arm64.zip` (or `nexus-macos-x64.zip`). |
| App exits or reports no OpenGL 3.3 | The Nexus requires an OpenGL 3.3 capable graphics driver and prints `The Nexus needs a graphics card with OpenGL 3.3` if it cannot open a window. Update your graphics drivers. On Linux, make sure Mesa or vendor OpenGL drivers and X11 (or XWayland) are installed; in a virtual machine or remote desktop session, enable 3D hardware acceleration. |
