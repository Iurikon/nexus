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
Keep assets/floor and assets/themes beside nexus.exe. The app looks for the
assets folder there and up to five parent folders. A theme without its art
shows simple shapes in its own colours.

Provider CLIs and keys
----------------------
The app drives external provider CLIs and does not bundle them. On first
launch, the setup screen checks which providers are ready and shows the
commands to run; one ready provider is enough. Paste commands in PowerShell:

- Claude: install with `irm https://claude.ai/install.ps1 | iex`, sign in
  with `claude auth login`, check with `claude auth status`. Found on PATH,
  in %USERPROFILE%\.local\bin\claude.exe, in the VS Code extension folder,
  or via "exe" in settings. Copies installed with npm are not found because
  The Nexus starts only .exe files.
- Codex: install with `irm https://chatgpt.com/codex/install.ps1 | iex`,
  sign in with `codex login`, check with `codex login status`. Found on
  PATH, in %LOCALAPPDATA%\Programs\OpenAI\Codex\bin\codex.exe,
  %LOCALAPPDATA%\OpenAI\Codex\bin, the VS Code extension folder, or via
  "exe" in settings. Copies installed with npm are not found because The
  Nexus starts only .exe files.
- Gemini: install with `irm https://antigravity.google/cli/install.ps1 | iex`,
  sign in with `agy login`, check with `agy login --status`. Found on PATH,
  in %LOCALAPPDATA%\agy\bin\agy.exe, or via "exe" in settings.
- DeepSeek: uses the Claude CLI with the DeepSeek base URL and the model
  deepseek-flash. Set the DEEPSEEK_API_KEY environment variable (User,
  Machine or process environment), replacing the placeholder:

    setx DEEPSEEK_API_KEY "paste-your-key-here"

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
