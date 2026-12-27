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
The app drives external provider CLIs and does not bundle them. Install and
sign in to the provider CLIs separately:

- Claude: install Claude Code so claude is on PATH (including ~/.local/bin,
  /usr/local/bin or /opt/homebrew/bin), or configure "exe" in settings. Sign in
  through the Claude CLI; the app uses your Claude login.
- Codex: install Codex CLI so codex is on PATH, or configure "exe".
- Gemini: install the Antigravity CLI so agy is on PATH, or configure "exe".
  Run agy once and sign in with your Google account.
- DeepSeek: uses the Claude CLI with the DeepSeek base URL and the model
  deepseek-flash. Set the DEEPSEEK_API_KEY environment variable.

Note: on macOS, an application started from Finder does not inherit shell
environment variables such as DEEPSEEK_API_KEY. To use DeepSeek, either start
the app from a terminal:

    /Applications/Nexus.app/Contents/MacOS/nexus

or set the variable for GUI apps before launching from Finder:

    launchctl setenv DEEPSEEK_API_KEY your-key-here
