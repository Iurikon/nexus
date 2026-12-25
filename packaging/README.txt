The Nexus - Windows x64
========================

Requirements
------------
- Windows 10 or Windows 11, 64-bit.
- OpenGL 3.3 capable graphics drivers.
- No installer and no administrator rights are needed.
- No Visual C++ Redistributable is needed: nexus.exe is built with the static
  MSVC runtime.

Running
-------
Extract nexus-windows-x64.zip into a folder of your choice and keep the
extracted layout intact. Run nexus.exe.

Assets
------
Keep the bundled assets/floor folder next to nexus.exe. The app looks for
assets/floor in the executable's folder and up to five parent folders. Without
the assets the floor is empty, but the app still starts.

Provider CLIs and keys
----------------------
The app drives external provider CLIs and does not bundle them. Install and
sign in to the provider CLIs separately:

- Claude: install Claude Code so claude.exe is on PATH, or configure "exe" in
  settings. Sign in through the Claude CLI; the app uses your Claude login.
- Codex: install Codex CLI so codex.exe is on PATH, or configure "exe". The
  app also finds it under the VS Code extension folder or
  %LOCALAPPDATA%\OpenAI\Codex\bin.
- Gemini: install the Antigravity CLI so agy.exe is on PATH, or configure "exe".
  The app also finds it under %LOCALAPPDATA%\agy\bin. Run agy once and sign in
  with your Google account; the app uses that sign-in, so no key is needed.
- DeepSeek: uses the Claude CLI with the DeepSeek base URL and the model
  deepseek-flash. Set the DEEPSEEK_API_KEY environment variable (User or
  Machine variable, or process environment).

Provider keys are read from the environment and are never stored in
config.json. Settings live in %LOCALAPPDATA%\Nexus\config.json. Do not put API
keys in config.json.

Unsigned executable and SmartScreen
-----------------------------------
nexus.exe is not code-signed. Windows SmartScreen may show "Windows protected
your PC". Choose "More info", then "Run anyway" to start the app.

Verify your download against SHA256SUMS.txt. In PowerShell:

    Get-FileHash -Algorithm SHA256 nexus-windows-x64.zip

Or with certutil:

    certutil -hashfile nexus-windows-x64.zip SHA256

Compare the printed hash with the matching line in SHA256SUMS.txt.
