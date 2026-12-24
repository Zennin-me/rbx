# Licence gate — executor wiring

The gate itself is the drop-in `auth/` folder taken from `C:\DEV\bewst auth`
(same sources, same wire contract, same server). This file documents only what
this loader adds around it.

## Two loaders from one tree

| Build | Command | Output | Gate |
|---|---|---|---|
| release | `executor\build.ps1` | `executor\bin\` | version floor → Premium file → locker unlock → key redeem |
| dev | `executor\build.ps1 -Dev` | `executor\bin\dev\` | none (compiled out) |

`build.ps1 -Dev` compiles `rbx-exec.exe` with `/DBEWST_DEV`; `build_cli.bat dev`
also drops `auth\LicenseGate.cpp`, `auth\LicenseFlow.cpp` and the `103 RCDATA`
resource from the link, so the dev binary contains no locker URL, no API base
and no `/api/lootlabs/*` strings at all. The dev folder gets the same
`executor.dll`, `bewst.me.exe` and `web\` assets, so it is a complete loader.

`bootstrap.ps1 -Dev` installs that folder to `%LOCALAPPDATA%\bewst.me-dev` and
`dist\bewst.me-dev`, and creates a `bewst.me (dev)` desktop shortcut, so the
release install is never touched.

## Where the gate runs

* `rbx-exec.exe` — every command except `auth`, `processes`, `list` and usage
  calls `auth_cli::ensure_authorized()` before dispatch, and
  `auth_cli::consume_launch()` immediately before `EnsureExecutor()` (the
  injection point). Dev builds return `true` from both.
* `bewst.me.exe` — `Program.Main` calls `AuthFlow.EnsureAuthorized()` before the
  shell, the WebView or the bridge exists. It asks the CLI
  (`rbx-exec auth status`) whether the gate is live; a dev CLI answers
  `gated:false`, so the dev loader never shows an unlock page. There is no
  C#-side wire implementation to drift out of sync.

## CLI surface

| Command | Purpose |
|---|---|
| `rbx-exec auth status` | JSON: `gated`, `build`, `channel`, `authorized`, `tier`, `premium`, `consumed`, `expires` |
| `rbx-exec auth begin` | version check, Premium file check, nonce registration, opens the locker; JSON `{status, nonce, url, opened}` or `{status:"premium"}` |
| `rbx-exec auth poll --nonce <32 hex>` | one claim poll; `pending` / `ready` (+`key`) / `failed` / `outdated` |
| `rbx-exec auth redeem --key <32 hex>` | burns the key, stores the launch record; `ok` / `rejected` |
| `rbx-exec auth premium` | verifies `bewst-premium.auth` beside the exe; `ok` / `missing` / `invalid` / `refused` |
| `rbx-exec auth login` | interactive console flow (direct CLI use) |
| `rbx-exec auth logout` | deletes the stored launch record |
| `rbx-exec auth consume` | consumes the stored session now (normally internal) |

The GUI drives `begin` → `poll` (every 2 s, 300 s cap) → `redeem`, exactly the
reference flow, without a console.

## Launch record

`%LOCALAPPDATA%\bewst.me\auth\authorization.json`, one line:

```json
{"tier":"locker","token":"<64 hex or p1.…>","issued":1729…,"expires":1729…,"consumed":false}
```

* The folder is created with an owner-only DACL (`D:P(A;OICI;FA;;;OW)`); the
  token is zeroed in memory whenever the record is rewritten.
* `expires` is the server's stamp from `/api/lootlabs/redeem`. Premium
  credentials do not carry one, so those records fall back to a 12 h window.
* The launch session is consumed against `/api/lootlabs/session` (or
  `/api/premium/session` for `p1.` tokens) exactly once — on the first
  injection of that record. After that the record stays authorised until
  `expires`, so repeat `exec`/`eval` calls and pipe re-attaches do not re-open
  the locker. A refused or expired record is deleted and the next guarded
  command asks for a fresh unlock.
* `rbx-exec auth login` and the GUI both write the record; nothing reads a
  "premium" flag out of the client itself.

## Server side

Unchanged: `C:\DEV\bewst auth\server\lootlabs\` is the reference. This loader
uses channel `3.6` and build `2026120702`, matching the deployed
`version.json` (`latest = minimum = 2026120702`). Raise `auth/Version.hpp` and
the server's `latest`/`minimum` together, or the gate returns
`ERROR_OLD_WIN_VERSION` before any unlock.

## Failure modes

* **No console** (GUI path): `ensure_authorized()` prints
  `{"status":"unlock_required"}` and exits 4 instead of blocking on stdin.
* **Server down**: `begin` reports `{status:"error", stage:"version"}`; the GUI
  shows "could not reach the licence server" and offers Try again.
* **Proxy / captive portal**: `WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY`, so a broken
  proxy fails loudly instead of silently skipping the gate.
* **Burned key**: a second `redeem` is `403` → `rejected`; the record is only
  written after a `200`.
* **Expired record**: deleted on the next guarded command.
* **Dev builds**: `auth status` reports `gated:false`, every locker command
  returns `{status:"disabled"}`, and `rbx-exec.exe` links no gate sources.
