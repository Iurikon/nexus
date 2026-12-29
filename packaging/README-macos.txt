The Nexus - macOS
=================

Requirements
------------
- macOS 14 (Sonoma) or newer.
- Choose nexus-macos-arm64.zip for Apple silicon or nexus-macos-x64.zip for
  Intel Macs.

Running
-------
Extract the zip archive and move Nexus.app to /Applications, or run it in
place.

Unsigned application (Gatekeeper)
---------------------------------
Nexus.app is signed ad hoc and is not notarized with an Apple Developer
certificate. macOS blocks the first launch with an unverified developer
message.

To open the app:
1. Try opening Nexus.app once (macOS will block it).
2. Open System Settings > Privacy & Security.
3. Scroll down to the Security section and choose "Open Anyway" next to Nexus.

Verify your download against SHA256SUMS.txt in Terminal:

    shasum -a 256 nexus-macos-arm64.zip

Compare the printed hash with the matching line in SHA256SUMS.txt.

Data folder
-----------
Settings, transcripts and scores are stored in:

    ~/Library/Application Support/Nexus/

Settings live in ~/Library/Application Support/Nexus/config.json. Do not put
API keys in config.json.

Provider CLIs and keys
----------------------
The app drives external provider CLIs and does not bundle them. On first
launch, the setup screen checks which providers are ready and shows the
commands to run; one ready provider is enough. Run commands in Terminal:

- Claude: install with `curl -fsSL https://claude.ai/install.sh | bash`,
  sign in with `claude auth login`, check with `claude auth status`. Found
  on PATH (including ~/.local/bin, /usr/local/bin and /opt/homebrew/bin),
  in the VS Code extension folder, or via "exe" in settings.
- Codex: install with `curl -fsSL https://chatgpt.com/codex/install.sh | sh`,
  sign in with `codex login`, check with `codex login status`. Found on PATH
  or via "exe" in settings.
- Gemini: install with
  `curl -fsSL https://antigravity.google/cli/install.sh | bash`, sign in
  with `agy login`, check with `agy login --status`. Found on PATH or via
  "exe" in settings.
- DeepSeek: uses the Claude CLI with the DeepSeek base URL and the model
  deepseek-flash. Set the DEEPSEEK_API_KEY environment variable.

Provider keys are read from the environment and are never stored in
config.json.

Note: on macOS, an application started from Finder does not inherit shell
environment variables such as DEEPSEEK_API_KEY. To use DeepSeek, either start
the app from a terminal:

    /Applications/Nexus.app/Contents/MacOS/nexus

or set the variable for GUI apps before launching from Finder (lasts until
the next restart; replace the placeholder):

    launchctl setenv DEEPSEEK_API_KEY "paste-your-key-here"
