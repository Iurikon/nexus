The Nexus - Linux
=================

Requirements
------------
- 64-bit Linux (x86_64): Debian 13+, Fedora 44+, or Arch Linux.
- OpenGL 3.3 capable graphics drivers and X11 (or XWayland).

Installing
----------
Debian:

    sudo apt install ./nexus_<version>-1_amd64.deb

Fedora:

    sudo dnf install ./nexus-<version>-1.fc44.x86_64.rpm

Arch Linux:

    sudo pacman -U nexus-<version>-1-x86_64.pkg.tar.zst

Verify your download against SHA256SUMS.txt:

    sha256sum -c --ignore-missing SHA256SUMS.txt

Running
-------
Launch "The Nexus" from your application menu, or run `nexus` in a terminal.

Optional desktop helpers
------------------------
- git: Source Control panel.
- zenity or kdialog: folder chooser dialog.
- xclip (X11) or wl-clipboard (Wayland): pasting screenshots from the clipboard.
- xdg-utils: opening links in your browser.

Data folder
-----------
Settings, transcripts and scores are stored in:

    $XDG_DATA_HOME/Nexus   (if XDG_DATA_HOME is an absolute path)
    ~/.local/share/Nexus   (otherwise)

Settings live in config.json inside that folder. Do not put API keys in
config.json.

Provider CLIs and keys
----------------------
The app drives external provider CLIs and does not bundle them. On first
launch, the setup screen checks which providers are ready and shows the
commands to run; one ready provider is enough. Run commands in a terminal:

- Claude: install with `curl -fsSL https://claude.ai/install.sh | bash`,
  sign in with `claude auth login`, check with `claude auth status`. Found
  on PATH (including ~/.local/bin and /usr/local/bin), in the VS Code
  extension folder, or via "exe" in settings.
- Codex: install with `curl -fsSL https://chatgpt.com/codex/install.sh | sh`,
  sign in with `codex login`, check with `codex login status`. Found on PATH
  or via "exe" in settings.
- Gemini: install with
  `curl -fsSL https://antigravity.google/cli/install.sh | bash`, sign in
  with `agy login`, check with `agy login --status`. Found on PATH or via
  "exe" in settings.
- DeepSeek: uses the Claude CLI with the DeepSeek base URL and the model
  deepseek-flash. Add this line (replacing the placeholder) to
  ~/.config/environment.d/nexus.conf and sign out of the desktop session
  and in again:

    DEEPSEEK_API_KEY=paste-your-key-here

  You can also export DEEPSEEK_API_KEY in a terminal and start `nexus` from
  there.

Provider keys are read from the environment and are never stored in
config.json.
