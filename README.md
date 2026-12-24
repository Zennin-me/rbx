# bewst.me executor workspace (rbx-stuff)

Working projects for Roblox Windows 0.751.0.7511602
(`version-c1f9d027352b4852`), the active pinned profile. The previous
0.751.0.7511594 (`version-43c2aca1168645f1`) profile is retired and kept only
as a reference dump under `offset-dumper/out/`:

* [`executor/`](executor/README.md) - **bewst.me** external injector, injected
  runtime DLL, CLI (`rbx-exec.exe`), C# WinForms + WebView2 liquid-glass GUI
  (`bewst.me.exe`) with Script Editor, Script Hub, bytecode signer, capability
  elevation, and teleport queue handler. Modularized into `src/cli/`,
  `src/dll/{lifecycle,vm,scripting,roblox,bytecode,filesystem,networking,crypto,logging}/`,
  `third_party/{luau,blake3,zstd}/`, and `gui/`.
  The GUI chrome is C# hosting an HTML/CSS/JS interface (`gui/web/`) over a JSON
  bridge. Runtime offsets come from the generated `include/executor_profile.hpp`
  emitted by `offset-dumper`; no version-specific offsets are hand-maintained in
  the executor. Build intermediates go to `%TEMP%\bewst.me-build\obj`; no `.obj`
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
* [`offset-dumper/out/`](offset-dumper/out) - dumps for the active
  `version-c1f9d027352b4852` build and the retired
  `version-43c2aca1168645f1` reference (offsets, structs, functions, fvalues,
  patches, decrypted images, and generated `executor_profile.hpp`; the dumper
  discovers runtime offsets, helpers and Hyperion patch sites structurally
  instead of using a static wildcard-signature table; see
  `version-c1f9d027352b4852/CHANGES.md`).

Build everything (profile sync, CLI, runtime DLL, GUI, violation-reader) and
install the folder layout:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\bootstrap.ps1
# or double-click bootstrap.bat
# existing build only: powershell -File .\executor\build.ps1
# after a Roblox update: powershell -File .\executor\build.ps1 -RefreshProfile
```

The release loader is licence-gated (`executor/auth/`, the drop-in gate from
`C:\DEV\bewst auth`): version floor, then `bewst-premium.auth` beside
`rbx-exec.exe` if present, then the locker unlock and key redeem. The gate runs
in `rbx-exec.exe` before any guarded command and consumes the single-use launch
session immediately before injection; the GUI asks the CLI whether the gate is
live before it creates its shell. Build the dev loader — same product, gate
compiled out, no locker page — with:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\executor\build.ps1 -Dev
# or install it to %LOCALAPPDATA%\bewst.me-dev:
powershell -NoProfile -ExecutionPolicy Bypass -File .\bootstrap.ps1 -Dev
```

`bin\dev\` is the dev loader; `bin\` stays the release build. See
`executor/auth/INTEGRATION.md`.

The bootstrapper builds into `%TEMP%\bewst.me-build\obj`, installs a clean
layout under `%LOCALAPPDATA%\bewst.me\` and `dist\bewst.me\`, copies the WebView2
UI assets (`bin\web\`) and `WebView2Loader.dll`, and creates the
workspace/log/script/autoexec/assets folders used by the runtime and GUI.

The **Script Hub** page is a live ScriptBlox library (no bundled/premade
scripts): it queries the ScriptBlox API for trending scripts, the browsable
catalogue, and keyword search (`/api/script/trending`, `/api/script/fetch`,
`/api/script/search`, and `/api/script/:id` details/source) through the GUI
bridge, with filters (Verified, Keyless, Unpatched, Universal, Free, Paid),
sorting, pagination, local favorites/usage stats, source preview, and import
into the editor or direct execution. It can also fetch a raw URL into the
editor and launch the Myriad test place (`79035306837882`) or the UNC/sUNC
baseplate with attachment. The GUI is a small, compact warm-graphite
liquid-glass desktop interface (920×610 default, resizable; translucent panels,
blurred backdrop, champagne accent, custom borderless chrome, Hanken Grotesk UI
+ JetBrains Mono code) rendered with HTML/CSS in WebView2: brand wordmark with a
text-tab navigation rail and sliding accent underline (Editor, Hub, Logs),
attached status chip, multi-tab Script Editor with Workspace/AutoExec file
browser, ScriptBlox Script Hub cards with detail previews, Executor Log, and
Settings with Appearance + Developer mode controls. The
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

The active `version-c1f9d027352b4852` profile injects cleanly with all 221
Hyperion patch sites applied (stealth encodings for every site), the runtime
pipe reaches ready state, `identifyexecutor()` returns `bewst.me`, and the Lua
environment can create/destroy Instances. The previous
`version-43c2aca1168645f1` validation snapshot (Myriad Standards 141/141, Myriad
Vulnerabilities 158/158 secured, UNC 83/83, sUNC 84/84, camera attached,
Luamor Compatibility Tester all pass, FlowAuth Arbix Hub UI in place
`537413528`, violation-reader injected check clean and self-test 6/6) is kept
in git history for the retired build; re-run the suites under `tests/harness/`
and `violation-reader` against the active c1 client after deployment.
