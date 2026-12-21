# bewst.me Violation Reader

A standalone C++ CLI that inspects a running Roblox 0.751.0.7511594
(`version-43c2aca1168645f1`) process for anti-cheat/detection artifacts produced
by the executor and reports them as human-readable text or JSON.

## What it checks

| Check | Detection |
| --- | --- |
| `.byfron` remap | Reads `RobloxPlayerBeta.dll`'s `.byfron` section from disk, walks its live pages with `VirtualQueryEx`, and flags pages mapped `MEM_PRIVATE` (a clean client maps the section `MEM_MAPPED`, or `MEM_IMAGE` on some builds). |
| Hyperion patch bytes | Compares all 106 patch sites from `offset-dumper/out/version-43c2aca1168645f1/patches.hpp` at `RobloxPlayerBeta.dll + rva` and reports matched/mismatched sites. |
| Suspicious modules | Enumerates target modules; flags executor/injected module names and modules loaded from outside Windows, Program Files, and Roblox install directories. |
| Suspicious threads | Enumerates target threads and resolves each start address to a module; flags threads starting inside suspicious modules or in private executable memory not backed by an image. |
| New crash dumps | Scans `%LOCALAPPDATA%\Roblox\logs\crashes\reports` for `.dmp`/`.mdmp` files written at or after the target process start time. |
| Player log `Blocked DLL` | Scans the newest non-CrashHandler Player `_last.log` (preferring target-version logs) for `Blocked DLL` / `BlockedDLL` / `Blocked module` lines. Known benign overlay blocks (NVIDIA ShadowPlay/`nvspcap*`, Discord hook, RTSS, Game Bar, generic overlay entries) are counted separately and do not raise a violation. |
| Target version | Records the process image path and product version and warns if it is not the pinned 0.751.0.7511594 / `version-43c2aca1168645f1` build. |

## Usage

```powershell
# One-shot check of the running RobloxPlayerBeta.exe
violation-reader.exe check

# JSON output for automation
violation-reader.exe check --json

# Target a specific PID / override crash or log directories
violation-reader.exe check --pid 1234 --json --crash-dir C:\path --log-file C:\path\player.log

# Continuous watch (NDJSON with --json; exits non-zero if any iteration sees a violation)
violation-reader.exe watch --interval 500 --iterations 10 --json

# Exercised self-test (synthetic clean and simulated-violation fixtures)
violation-reader.exe selftest
violation-reader.exe selftest --simulate-violation --json
```

Exit codes:

* `0` – clean (no violations)
* `1` – one or more violations detected (also returned by `selftest --simulate-violation`)
* `2` – no Roblox target / usage error / internal failure

`--json` emits a single JSON object for `check` and `selftest`, and one compact
JSON object per line for `watch`.

## Self-test

`selftest --simulate-violation` builds a synthetic fixture that exercises the
real crash-dump scanner and Player-log parser, plus synthetic `.byfron`
(private pages + 106/106 matched patches), module, and thread data. It expects
findings for all of the following and exits `1`:

* `byfron_private_remap`
* `byfron_patches_applied`
* `suspicious_module`
* `suspicious_thread`
* `crash_dump_created`
* `player_log_blocked_dll`

`selftest` without the flag verifies the clean path exits `0` with no findings.

## Integration with the executor

`rbx-exec.exe violations ...` forwards all arguments to a sibling
`violation-reader.exe` (or to `..\..\violation-reader\bin\violation-reader.exe`)
and returns its exit code. For example:

```powershell
rbx-exec.exe violations check --json
rbx-exec.exe violations selftest --simulate-violation --json
```

## Build

Requires Visual Studio C++ x64 tools and the pinned patch table at
`..\offset-dumper\out\version-43c2aca1168645f1\patches.hpp`.

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1
# or
.\build.bat
```

Output: `violation-reader\bin\violation-reader.exe`
