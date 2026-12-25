# Rules for agents working on Nexus

You may have been started by the Nexus app itself, from `build/Release/nexus.exe`.

- **Build in `build/t1-core`, never directly in `build/`.** Windows locks
  `build/Release/nexus.exe` while Nexus runs, so a build there fails. Rebuild it
  only when the user asks, and only when Nexus is closed.
- **Never stop a `nexus.exe` you did not start.** It may be the one running you.
  Close every instance you start before you finish, by process id.

Build commands (the CMake on PATH is too old, use this one):

```
"C:/Program Files/Microsoft Visual Studio/18/Community/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe" -S . -B build/t1-core -G "Visual Studio 18 2026" -A x64
"C:/Program Files/Microsoft Visual Studio/18/Community/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe" --build build/t1-core --config Release -- -m -v:m -nologo
```

Tools, code areas, test rules and commit rules are in `EXECUTOR.md`.
