# bewst.me executor workspace (rbx-stuff)

Working projects for Roblox Windows 0.751.0.7511594
(`version-43c2aca1168645f1`) with a captured dump/profile for the newer
0.751.0.7511602 (`version-c1f9d027352b4852`) build:

* [`executor/`](executor/README.md) - **bewst.me** external injector, injected
  runtime DLL, CLI (`rbx-exec.exe`), C# WinForms + WebView2 liquid-glass GUI
  (`bewst.me.exe`) with Script Editor, Script Hub, bytecode signer, capability
  elevation, and teleport queue handler. Modularized into `src/cli/`,
  `src/dll/{lifecycle,vm,scripting,roblox,bytecode,filesystem,networking,crypto,logging}/`,
  `third_party/{luau,blake3,zstd}/`, and `gui/`.
  The GUI chrome is C# hosting an HTML/CSS/JS interface (`gui/web/`) over a JSON
  bridge. Runtime offsets come from the generated `include/executor_profile.hpp`
  emitted by `offset-dumper`; no version-specific offsets are hand-maintained in
  the executor. Build intermediates go to `%TEMP%\northstar-build\obj`; no `.obj`
  files are kept in the workspace.
* [`bootstrap.ps1`](bootstrap.ps1) / `bootstrap.bat` - bootstrapper/installer
  that builds the project and creates the bewst.me folder layout
  (`%LOCALAPPDATA%\bewst.me\{bin,bin\web,profiles,scripts,autoexec,workspace,logs,dumps,assets}`
  plus `dist\bewst.me\`), copies `WebView2Loader.dll` and the UI assets, writes a
  launcher and optional desktop shortcut.
* [`violation-reader/`](violation-reader/README.md) - C++ detection CLI
  (`violation-reader.exe`) that verifies `.byfron` private remapping and the
  patch table, suspicious modules/threads, new crash dumps, and Player-log
  `Blocked DLL` detections.
* [`offset-dumper/out/`](offset-dumper/out) - dumps for both
  `version-43c2aca1168645f1` and the newer `version-c1f9d027352b4852` (offsets,
  structs, functions, fvalues, patches, decrypted images, and generated
  `executor_profile.hpp`; see `version-c1f9d027352b4852/CHANGES.md`).

Build everything (profile sync, CLI, runtime DLL, GUI, violation-reader) and
install the folder layout:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\bootstrap.ps1
# or double-click bootstrap.bat
# existing build only: powershell -File .\executor\build.ps1
# after a Roblox update: powershell -File .\executor\build.ps1 -RefreshProfile
```

The bootstrapper builds into `%TEMP%\northstar-build\obj`, installs a clean
layout under `%LOCALAPPDATA%\bewst.me\` and `dist\bewst.me\`, copies the WebView2
UI assets (`bin\web\`) and `WebView2Loader.dll`, and creates the
workspace/log/script/autoexec/assets folders used by the runtime and GUI.

The **Script Hub** page bundles the smoke test, UNC (83/83), sUNC (84/84), and
Myriad 2.4.0 suites, and can launch the Myriad test place
(`79035306837882`) or the UNC/sUNC baseplate with attachment. The GUI is a
small, compact warm-graphite liquid-glass desktop interface (920×610
default, resizable; translucent panels, blurred backdrop, champagne accent,
custom borderless chrome, Hanken Grotesk UI + JetBrains Mono code) rendered
with HTML/CSS in WebView2: brand wordmark with a text-tab navigation rail and
sliding accent underline (Editor, Hub, Logs), attached status chip, multi-tab
Script Editor with Workspace/AutoExec file browser, index-style Script Hub
rows (no card grid or decorative kickers), Executor Log, and Settings with
Appearance + Developer mode controls. The
Violations tab is hidden by default and enabled with
Settings → Developer mode. The TP handler still exists at runtime; its old GUI
tab was removed. Custom background images and animated GIFs can be chosen from
Settings or the top-bar image button; they are copied into
`%LOCALAPPDATA%\bewst.me\assets\` and remembered in `config.json` together with
the dim/blur/accent settings. Requires the Microsoft Edge WebView2 Runtime
(preinstalled on current Windows 10/11). The Impeccable design skill is
installed for this project under `.opencode/skills/impeccable/` (plus
`.opencode/commands/impeccable.md`); the web UI passes its detector with
0 findings.

Run from the GUI:

```powershell
.\executor\bin\bewst.me.exe
```

Or from the CLI:

```powershell
.\executor\bin\rbx-exec.exe inject                  # launches pinned Roblox at home
.\executor\bin\rbx-exec.exe inject --place 79035306837882
.\executor\bin\rbx-exec.exe attach --pid <pid>     # attach; relaunches pinned build if unsupported
.\executor\bin\rbx-exec.exe processes
.\executor\bin\rbx-exec.exe eval "return Instance.new('Part').ClassName"
.\executor\bin\rbx-exec.exe violations check --json
```

`inject` without `--place` opens Roblox at home (`roblox://home`); it no
longer forces Natural Disaster Survival (`189707`). Pass `--place <id>` to
launch directly into a specific experience.

Validation on the default `version-43c2aca1168645f1` profile: Myriad Standards
141/141, Myriad Vulnerabilities 158/158 secured (0 vulnerable, 0 ambiguous),
UNC 83/83, sUNC 84/84, camera attached, `identifyexecutor()` returns
`bewst.me`, Luamor Compatibility Tester all pass (including protected script
`callback`), FlowAuth Arbix Hub UI loads in place `537413528`, violation-reader
injected check clean (0 violations/warnings, exit 0), reader self-test still
detects all 6 simulated violation classes (exit 1), and repeated game swaps
(3 teleports + shutdown/rejoin with active Heartbeat/task callbacks) stay
attached without crashing.
