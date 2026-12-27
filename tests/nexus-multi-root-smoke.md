# Nexus multi-folder workspace smoke checks

Run on Windows against `docs/design/multi-root-workspaces.md` §6.7. Record the
build, capture size and observations with the artifacts. Use scratch Nexus
data. Close each Nexus process you start by its own process ID.

## Screenshots

- [ ] **I1** Run the baseline and new builds with
  `--demo --screenshot <output> --frames 1500 --size 1600x900`. Save both PNGs.
  Compare the images outside the Floor menu bar. The new bar has a
  `Workspace` menu between `View` and `New office`.
- [ ] **I2** Run the new build with
  `--demo --screenshot <output> --multi-root --frames 1500 --size <size>`
  at both `1600x900` and `1280x720`. Save both PNGs. The overview lists
  `aurora`, `aurora-assets` and `forecast-service`. Look for task paths such as
  `aurora/src/ui` and check for clipping at the two sizes.

## Saved workspace

From the repository in Git Bash, set up and launch a scratch instance.

```bash
T=$(mktemp -d)
mkdir -p "$T/data" "$T/ws/app/src" "$T/server/src" "$T/other/app" "$T/extra"
for d in "$T/ws/app" "$T/server"; do
  git -C "$d" init -q
  echo "Hello from $d" > "$d/README.md"
done
printf '{\n\t// my workspace\n\t"folders": [\n\t\t{"path": "app"},\n\t\t{"path": "../server"},\n\t\t{"path": "../other/app"},\n\t\t{"path": "../gone"},\n\t],\n\t"settings": {"editor.tabSize": 2}\n}\n' > "$T/ws/aurora.code-workspace"
LOCALAPPDATA=$(cygpath -w "$T/data") build/t1-core/Release/nexus.exe &
NEXUS_PID=$!
```

- [ ] **I3** Open `aurora.code-workspace` through the Workspace menu. Confirm
  the first-open question lists all four paths. After accepting, look for office
  `aurora` and roots `app`, `server`, `app-2` and disabled
  `gone (not found)`. Open both README tabs and check their labels and contents.
  Run `cd` in the `app` and `server` terminals and switch back to verify
  independent shell state. Open Source Control, type a commit message in one
  repository, switch repositories, then return and confirm it is retained.
- [ ] **I4** Open `ws/app` as a plain folder, add `extra`, and verify that
  the result is untitled and appears in Open Recent. Open and edit files in
  both folders. Remove `extra`, cancel once, then discard when prompted.
  The `app` edit stays dirty, the workspace returns to a plain folder and
  the untitled entry disappears. Add `extra` again, Save Workspace As
  `scratch` and verify the extension is added. Close this process, restart
  with the same scratch data, and verify that `scratch.code-workspace`
  reopens. Try opening the file from another office and verify focus returns
  to the office that owns it.
- [ ] **I5** Open the saved file in VS Code and compare its roots to Nexus.
  Change a workspace setting and add a comment outside the folders array.
  In Nexus add another folder, then verify the setting and comment survive
  on disk. Save the resulting file with the inspection notes.
- [ ] **I6** With explicit user consent, run once per provider in the I3
  workspace. Have a read-only task read `server/README.md`, then have a write
  task create `server/src/smoke.txt` within its assigned scope. Record the
  transcript, verify the read opens no permission card, and verify the new
  file appears only during the write task. This check uses real provider
  tokens. Record it as pending if consent has not been granted.

Record pass or fail with evidence for each check. Close the scratch Nexus
process before removing the scratch data and workspace folders.
