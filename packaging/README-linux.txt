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
The app drives external provider CLIs and does not bundle them. Install and
sign in to the provider CLIs separately:

- Claude: install Claude Code so claude is on PATH (including ~/.local/bin or
  /usr/local/bin), or configure "exe" in settings. Sign in through the Claude
  CLI; the app uses your Claude login.
- Codex: install Codex CLI so codex is on PATH, or configure "exe".
- Gemini: install the Antigravity CLI so agy is on PATH, or configure "exe".
  Run agy once and sign in with your Google account.
- DeepSeek: uses the Claude CLI with the DeepSeek base URL and the model
  deepseek-flash. Set the DEEPSEEK_API_KEY environment variable in your
  environment. Provider keys are read from the environment and never stored in
  config.json.
