# bewst.me auth — drop-in licence gate

## Automatic Premium file (current release gate)

An active member downloads `bewst-premium.auth` from the Premium page and puts
it beside the loader `.exe`. `auth_gate::require()` and
`auth_gate::require_session()` detect it automatically after the version check.
There is no Premium option in the loader. The file is an opaque encrypted bearer
credential; the loader sends it to `POST https://bewst.me/api/premium/authorize`
and uses the server's decision. Invalid or refused files fall through to the
existing key/ad unlock. The server binds the file to the first successful
launch IP, rechecks membership on every launch, and allows an owner IP reset
every 48 hours or an administrator ticket reset.

For a second stage, `require_session()` yields a `p1.<64 hex>` token for
Premium. `consume_session()` routes that token to
`POST /api/premium/session`; ordinary 64-hex LootLabs sessions still go to
`POST /api/lootlabs/session`. Both are single use. Use the same two calls in
another loader. Do not implement a local “has Premium” switch. Full wire
contract, reset rules, and security limits are in the site repository at
`docs/PREMIUM-LOADER.md`.

Self-contained C++17 gate for bewst.me loaders. Copy `auth/` into each loader,
compile one resource, call one function, then rebuild the product binary.

- **Scope:** proves the operator completed a locker unlock before the loader
  does anything sensitive, enforces a minimum build, and optionally hands the
  runtime a single-use launch session.
- **Not:** DRM, not hardware binding, not obfuscation. The client trusts the
  server's answer; the key is only as good as the endpoint behind it.

## Layout

| Path | Role |
|---|---|
| `auth/AuthGate.hxx` | **Entry point.** `auth_gate::require()`, `require_session()`, `consume_session()`, `embedded_config()`. Selects the variant by define. |
| `auth/LicenseGate.hpp` / `.cpp` | Wire format: config parsing, HTTPS + JSON transport, version/claim/redeem/session calls. |
| `auth/LicenseFlow.hpp` / `.cpp` | Interactive flow: nonce, open locker in browser, poll for the key, retry/cancel. |
| `auth/LicensePrompt.hpp` | Console wrapper around `license_flow::login` (hides typed input, sets window title). |
| `auth/KeyGate.hxx` | Alternative gate: plaintext test-key list over HTTPS. No server logic needed. |
| `auth/Version.hpp` | `bewst::buildNumber` / `releaseChannel` — the build floor the server enforces. |
| `res/lootlabs.rc` | `103 RCDATA "lootlabs.txt"` — how the client learns its endpoints. |
| `res/lootlabs.txt` | The two-line config: locker link, API base. |
| `src/main.cpp` | Reference loader: gate once, menu on the cached result, session consumed once. |
| `server/lootlabs/` | Reference server (PHP): `begin`, `claim`, `redeem`, `session`, `version`, `postback`, schema, tests. |
| `server/DEPLOY-SESSION.md` | Deployment notes for the server half. |

## How it works

```
 loader start
   |
   |-- auth_gate::require()          (or require_session() — see Variants)
   |
   +-> resource 103 (RCDATA) ---------------------- 2 lines: locker URL, API base
   |     ReadConfig(): must be 2 printable lines, both absolute HTTPS,
   |     no trailing slash, host must contain a dot
   |
   +-> GET  {api}/api/lootlabs/version?build={buildNumber}&channel={channel}
   |     -> {"status":"ok","latest":N,"minimum":N,"download":"...","channel":"3.6"}
   |     build < minimum        => refuse (outdatedBuild = ERROR_OLD_WIN_VERSION)
   |     channel != ours       => refuse
   |
   +-> license_prompt::login()   (echo off, title "bewst.me")
         |
         +-> nonce = BCryptGenRandom(16 bytes) as 32 lowercase hex
         +-> GET {api}/api/lootlabs/claim?nonce=..&build=..&channel=..
         |     first call registers the nonce so a provider postback cannot
         |     arrive before the loader is listening
         +-> ShellExecute {api}/api/lootlabs/begin?nonce=..&build=..&channel=..
         |     server 302s to the locker with &puid=<nonce> and sets a
         |     bewst_unlock_nonce cookie; the provider posts back when done
         +-> poll claim every 2 s, up to 300 s
         |     200 pending -> keep polling
         |     200 ready   -> {"status":"ready","key":"<32 hex>"}
         |     404/409/410 -> dead nonce, ask for a fresh link
         |     426         -> outdated build
         +-> Q + Enter cancels at any point
   |
   +-> redeem
         POST {api}/api/lootlabs/redeem   {"key":"<32 hex>"}
           200 {"status":"ok","session":"<64 hex>","expires":<unix>}
           403 unknown/used key     410 expired key
         RedeemKey()     -> key burned, nothing returned      (require())
         RedeemSession() -> key burned + session token        (require_session())
   |
   +-> optional, once, right before the sensitive work:
         POST {api}/api/lootlabs/session  {"session":"<64 hex>"}
           200 ok (token consumed) | 403 unknown/used | 410 expired
         auth_gate::consume_session(token)
```

The key and the session are single use. A second redeem of the same key is
`403`, and a second `VerifySession` with the same token is `403` — by design,
so a captured pair cannot be replayed.

## Server contract

Base URL is line 2 of `lootlabs.txt` (this copy: `https://bewst.me`).

| Endpoint | Method | Input | Success | Failure |
|---|---|---|---|---|
| `/api/lootlabs/version` | GET | `build`, `channel` | `200 {status,latest,minimum,download,channel}` | `400` malformed build |
| `/api/lootlabs/begin` | GET | `nonce` (32 hex), `build` | `302` to locker, sets cookie | `400`, `426` old build, `503` locker unset |
| `/api/lootlabs/claim` | GET | `nonce`, `build`, `channel` | `200 {status:"pending"}` or `{status:"ready",key}` | `404`/`409`/`410`, `426` old build |
| `/api/lootlabs/redeem` | POST | `{"key":"<32 hex>"}` | `200 {status:"ok",session,expires}` | `403` bad key, `410` expired, `429` rate limited |
| `/api/lootlabs/session` | POST | `{"session":"<64 hex>"}` | `200 {status:"ok"}` | `403` bad/used, `410` expired, `429` |
| `/api/lootlabs/postback` | GET | `s` (shared secret) + provider params | `200 {status:"ok"}` | `403` bad secret |

Token shapes are strict on both sides: keys are 32 lowercase hex, sessions are
64 lowercase hex, nonces are 32 lowercase hex. `ValidToken` / `ParseSession`
reject anything else before a request is made.

`server/lootlabs/version.json` and `auth/Version.hpp` are two halves of one
value: bump `buildNumber`, and bump `minimum` when the old client must stop
working.

## Transport rules already implemented

- WinHTTP, `WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY` (honours the machine proxy).
- 5 s resolve / connect / send / receive timeouts.
- Redirects and cookies disabled; `Cache-Control: no-cache, no-store` on every
  request.
- Response bodies capped at 8 KB; JSON parsed with `Windows.Data.Json` under an
  MTA, exceptions contained.
- Request bodies carrying a key or session are `SecureZeroMemory`d after use.
- Rejected URLs: non-HTTPS, userinfo (`user@host`), missing dot in the host,
  non-alphanumeric host characters, trailing slash.

## Build wiring

| Requirement | Value |
|---|---|
| Language | C++17 (`/std:c++17`) or newer |
| Defines | none for the LootLabs gate; `BEWST_KEY_AUTH` for the test-key gate; `BEWST_AUTH_NONE` or `BEWST_DEV` to bypass |
| Libraries | `Winhttp.lib`, `Bcrypt.lib`, `Shell32.lib`, `WindowsApp.lib` |
| SDK component | **C++/WinRT** (for `<winrt/Windows.Data.Json.h>`), Windows SDK 10.0.17763+ |
| Subsystem | **Console.** `license_prompt::login` writes to the console handle |
| Resource | `res/lootlabs.rc` compiled into the binary; `103 RCDATA` of type 10 |
| Include root | the project root, so `#include <auth/AuthGate.hxx>` resolves |

`WindowsApp.lib` is what pulls in the WinRT activation for `JsonObject`. Without
the C++/WinRT component the build fails on the `winrt/...` includes, not on
link — install the component rather than hand-rolling JSON.

This folder builds as-is:

```bat
MSBuild auth.sln /p:Configuration=Release /p:Platform=x64
```

## Drop-in steps

1. Copy this `auth/` folder into `<other-loader>/auth/`.
2. Add `auth/LicenseGate.cpp` and `auth/LicenseFlow.cpp` as compiled sources.
3. Add `res/lootlabs.rc` as a **Resource Compiler** item (not a header), and
   keep `lootlabs.txt` beside the `.rc` — the path in the `.rc` is relative to
   the resource file.
4. Set the project's `AdditionalIncludeDirectories` to the loader root so
   `#include <auth/AuthGate.hxx>` resolves (or use a relative include).
5. Set `bewst::buildNumber` and `bewst::releaseChannel` in `auth/Version.hpp` to
   this loader's own values, and publish the same `minimum`/`latest` in the
   server's `version.json`.
6. Gate at the very top of `main`, before any driver, kernel or game work, and
   cache the result:
   ```cpp
   #include <auth/AuthGate.hxx>

   int main() {
       if (!auth_gate::require())
           return 1;

       // ... loader
   }
   ```
7. If the loader has a second stage that must prove the launch (injected
   module, remote process), use the session variant and consume the token once:
   ```cpp
   std::string session;
   if (!auth_gate::require_session(session))
       return 1;

   // ... right before touching the driver / game
   if (!session.empty() && !auth_gate::consume_session(session))
       return 1;
   session.clear();
   ```
   `src/main.cpp` is exactly this shape with a menu on top — copy it.
8. Call the gate **before** any network spoofing. A loader that rewrites the MAC
   or ARP table first will fail its own redeem.
9. Cache the result. `require()` is interactive; call it once, store the bool,
   and let the menu reuse it. (`src/main.cpp` runs the gate once and then loops
   on `[1]`/`[2]` without re-prompting.)

## Variants

| Solution configuration | Define | Behaviour |
|---|---|---|
| `Release` | *(none)* | version floor + browser unlock + redeem |
| `Debug` | `_DEBUG` | the same gate, unoptimised |
| `KeyAuth` | `BEWST_KEY_AUTH` | prompts for a key, checks a plaintext HTTPS list; no server code needed |
| `Dev` | `BEWST_DEV` | no gate, prints one line and continues |

`BEWST_AUTH_NONE` is the explicit spelling; `BEWST_DEV` sets it for you.

`auth/KeyGate.hxx` keeps its list location in `kHost` / `kPath`:

```cpp
inline constexpr wchar_t kHost[] = L"pastebin.com";
inline constexpr wchar_t kPath[] = L"/raw/5x2Tdx25";
```

`bewst.me/woofer` is the WinHTTP **user agent** string, not a URL. The request
only downloads the list and compares it locally — no machine identifier is sent
— so a leaked list is a leaked gate. Rotate it, do not publish the repository.

## Failure modes and operational notes

- **No console.** `license_prompt::login` and `license_flow::login` write to
  `STD_OUTPUT_HANDLE`. In a GUI loader, supply your own prompt and call
  `license_flow::login(config, config.locker, authorize)` directly.
- **`require()` per menu action.** Every call opens a browser tab. Cache it.
- **Reusing a key.** `RedeemKey` burns it; the second attempt is `403`, which the
  flow reports as "the server rejected that key".
- **Burning the session too early.** `consume_session` consumes the token. If
  the loader retries it, the retry fails. Verify once, then act.
- **`embedded_config()` in a no-gate build.** It is defined in every variant now,
  so a host's dev-only checks can still read RCDATA 103 with `BEWST_AUTH_NONE`
  or `BEWST_DEV`. It returns empty only when the resource was not compiled in.
- **Version skew.** Client `buildNumber` below server `minimum` cannot even
  register a nonce (`426` before storage). Keep `version.json` in step.
- **Channel mismatch.** `CheckVersion` refuses a response whose `channel` is not
  the client's. Do not reuse a channel string across unrelated products unless
  you intend the same build floor.
- **Proxy / captive portal.** `AUTOMATIC_PROXY` is deliberate; a machine with a
  broken proxy gets `ERROR_SERVICE_NOT_ACTIVE`, not a silent key.
- **Firewall during spoofing.** See step 8.
- **Resource id.** `103` is hardcoded in `AuthGate.hxx::embedded_config()`; if
  the host project already uses 103 for something else, change both.
- **Rebranding.** `SetConsoleTitleW(L"bewst.me")` in `LicensePrompt.hpp`, the
  user agent in `LicenseGate.cpp`, the "Download the latest from https://bewst.me"
  line in `AuthGate.hxx`, and the `bewst::` namespace strings are the only
  cosmetic branding.
- **Server side.** `server/lootlabs/config.example.php` must become `config.php`
  with a real `locker_url`, DB path and postback secret. Do not commit it.

## Handing this to an LLM

Paste this block with the folder:

> Add the licence gate in `auth/` to this loader. Use `auth_gate::require()` at
> the top of `main`, before any driver/kernel/game work, and cache the result.
> If the loader has an injected stage, use `auth_gate::require_session()` and
> call `auth_gate::consume_session()` exactly once immediately before that stage.
> Wire `auth/LicenseGate.cpp`, `auth/LicenseFlow.cpp`, the `103 RCDATA` resource
> from `res/lootlabs.rc`, `/std:c++17`, the C++/WinRT component, and
> `Winhttp.lib Bcrypt.lib Shell32.lib WindowsApp.lib`. Set `buildNumber` and
> `releaseChannel` in `auth/Version.hpp`. Do not call the gate after any network
> spoofing, and do not re-prompt per menu action. `src/main.cpp` shows the
> expected shape.
