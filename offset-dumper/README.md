# rbx-offset-dumper

A runtime offset and anti-tamper patch dumper for the Windows x64 Roblox client
(`RobloxPlayerBeta.exe`). It connects to the live client, snapshots the protected
modules, decrypts `RobloxPlayerBeta.exe`'s Hyperion-encrypted `.text` with a Unicorn
emulation of the client's page decryptor, and emits:

- `offsets.hpp` — engine/Luau offsets in the Lonkly-style `Offsets` header plus the
  `Roblox` wrapper helpers.
- `offsets.json` / `offsets_report.txt` — every resolved field with its value,
  source and unresolved status.
- `print` offsets — both `Offsets::Print` (the internal F9 developer-console print,
  `void Print(int type, const char* fmt, ...)`) and `Offsets::PrintLua` / `luaB_print`
  (Luau's `print()` builtin), with `Offsets::Luau::luaB_print` also emitted.
- `structs.hpp` — C++ structure layouts for engine objects and Luau VM internals
  (`TValue`, `TString`, `LuaTable`, `Closure`, `Proto`, `CallInfo`, `lua_State`,
  `global_State`, etc.).
- `functions.hpp` — all resolved named function RVAs grouped by namespace
  (`Functions::Luau::*`, `Functions::Misc::*`, `Functions::Task::*`, ...).
- `functions.csv` — every `.pdata` function entry (`begin_rva,end_rva,size,unwind_rva`).
- `fvalues.hpp` — live Luau `FValue<bool>` and `FValue<int>` fast-flag lists with
  names, current values, dynamic flags and versions, discovered from the live
  `.data` linked lists.
- `patches.hpp` / `patches_report.txt` — Hyperion / `RobloxPlayerBeta.dll` bypass
  patches and per-site detection evidence.
- `executor_profile.hpp` — generated runtime profile for **bewst.me**
  (`Target::kVersion`, `Target::kRobloxVersion`, and every `R::*` offset used by
  the injected DLL). It is emitted from the same scan as `offsets.json`, covers
  all executor entry points (`LuaResume`, `LuaDCallInt`, `lua_settop`,
  `lua_pushlstring`, `luaH_new`, `luaF_cloneproto`, `lua_newuserdata_tagged`,
  `EffectiveCaps`, `DefaultCapsMask`, bytecode signer tables, bytecode magic and
  the Luau/lua_State/Closure/Table layout fields) and carries an `#error` guard
  listing any unresolved required key so builds cannot silently use zeroed
  offsets. `executor/sync_profile.ps1` copies the newest complete profile into
  `executor/include/` and regenerates the GUI's version constants; offsets are
  never hand-written per Roblox update.

The checked-in runs are under `out/`:

- `out/version-43c2aca1168645f1/` — Roblox 0.751.0.7511594 (previous production build; 106 patch sites across all 13 groups; used by the executor's default profile).
- `out/version-c1f9d027352b4852/` — Roblox 0.751.0.7511602 (current auto-updated build, dumped 2026-12-19; 98.72% `.text` decrypted, 502 offsets resolved, 128 patch sites detected — see `out/version-c1f9d027352b4852/CHANGES.md` for the delta table and the 10 patch groups not detected in the updated Hyperion module).

## Build

Requires Visual Studio C++ build tools (MSVC x64). Unicorn 2.1.4 and Capstone 5.0.6
are vendored under `third_party/` with their license files.

```powershell
powershell -ExecutionPolicy Bypass -File .\build.ps1
```

Outputs in `bin/`:

| File | Purpose |
| --- | --- |
| `dumper.exe` | Main dumper (snapshot, patch scan, offset scan, headers) |
| `rbx_decrypt.exe` | Runtime `.text` decryptor (Unicorn emulation of Hyperion) |
| `unicorn.dll` | Unicorn runtime required by `rbx_decrypt.exe` |

## Usage

With Roblox running (the tray client is enough for the main probes; being in a game
or having used more features of the client decrypts more code pages):

```powershell
# Full pipeline: snapshot live modules -> decrypt .text -> patches -> offsets/structs/functions/fvalues
.\bin\dumper.exe --out out

# Fast re-scan (about 14 s) using an existing decrypted image
.\bin\dumper.exe --decrypted .\out\version-<hash>\dump\RobloxPlayerBeta.exe.decrypted.exe `
                 --dll "C:\Users\<user>\AppData\Local\Roblox\Versions\version-<hash>\RobloxPlayerBeta.dll" `
                 --out out

# Only scan the on-disk DLL for Hyperion patches (about 1 s)
.\bin\dumper.exe --patches-only --dll "C:\Users\<user>\AppData\Local\Roblox\Versions\version-<hash>\RobloxPlayerBeta.dll" `
                 --version version-<hash> --out out

# Only snapshot the live modules + KiUserExceptionDispatcher hook RVA
.\bin\dumper.exe --dump-only --out out

# Reuse existing dump files and/or decrypted image
.\bin\dumper.exe --out out --reuse-dumps --reuse-decrypted
```

Useful flags: `--pid <id>`, `--version <string>`, `--no-live` (static part only),
`--offsets-only`, `--skip-decrypt`. `RBX_PATCH_DEBUG=1` prints every detected patch
group/site and its evidence to stderr; `RBX_OFFSET_DEBUG=1` does the same for the
offset detectors.

### Outputs

```
out/<version>/
  patches.hpp          Hyperion patch table
  patches_report.txt   per-site detection evidence and patch bytes
  offsets.hpp          C++ offsets header (engine + Luau + executor helpers)
  offsets.json         machine-readable field map (value, found, source)
  offsets_report.txt   per-field resolution report
  executor_profile.hpp generated bewst.me runtime profile (all R::* offsets + target versions)
  structs.hpp          engine and Luau VM structure layouts
  functions.hpp        named function RVAs grouped by namespace
  functions.csv        all .pdata function entries (273,577 for this build)
  fvalues.hpp          Luau FValue<bool>/FValue<int> live fast-flag lists
  dump/
    RobloxPlayerBeta.exe.dump.exe        live flat image snapshot
    RobloxPlayerBeta.dll.dump.exe        live flat image snapshot
    RobloxPlayerBeta.exe.decrypted.exe   decrypted/rebased image
    dump_report.txt                      KuedHandler RVA for the decryptor
```

The full pipeline takes about 4 minutes for this build (Unicorn emulation of the
Hyperion page decryptor). The patch scan takes about 1 second; the offset/function
scan plus new output generation takes about 14 seconds.

## How it works

### 1. Live snapshot (`src/core/process.cpp`)

- Attaches to `RobloxPlayerBeta.exe` with `PROCESS_VM_READ | PROCESS_VM_OPERATION |
  PROCESS_QUERY_INFORMATION`.
- Walks each module page by page. Readable pages are read with `ReadProcessMemory`;
  `PAGE_NOACCESS` pages are temporarily moved to `PAGE_EXECUTE_READ` with
  `NtProtectVirtualMemory`, read, and restored. This captures the encrypted pages
  too, which the decryptor needs as its starting image.
- Resolves Hyperion's `KiUserExceptionDispatcher` hook by decoding the jump chain in
  the target's `ntdll!KiUserExceptionDispatcher` and following its wrapper call into
  `RobloxPlayerBeta.dll`; writes that RVA next to the snapshots for `rbx_decrypt.exe`.

### 2. Runtime `.text` decryption (`src/decrypt_runtime.cpp`)

Adapted from the reference `ahh-main/decrypt_rbx.cpp` tool. It emulates Hyperion's
exception-based page decryptor in Unicorn (with the live process used for
KuedHandler/secret-buffer resolution and page recovery), decrypts the `.text`
clusters that are recoverable, resolves the lazy IAT and INT3 branch traps, rebuilds
`.idata`/`.pdata`, and rebases the image to `0x140000000`.

On this client state it decrypted 85.58% of `.text` pages (3884/26937 still
encrypted). Pages that stay encrypted are reported honestly as `NOT DETECTED` for any
function whose signature lies on them.

### 3. Hyperion patch table (`src/patch_scanner.cpp`)

Every site is discovered from the instruction/byte structure of the supplied
`RobloxPlayerBeta.dll` (`.byfron` section); no patch RVA is hard-coded in the scanner.
The report records the reason each site matched.

Group | Detection | Patch
--- | --- | ---
Control Flow Guard | `movabs r11,0x7FFFFFFFFFFF; cmp rax,r11; ja ...` bitmap check | `FF E0 C3` (`jmp rax; ret`)
Remap Check | `add r13,[rbp+a]; cmp r13,[rbp+b]; jae rel32` | `90 E9` (force rel32 branch, target preserved)
NtCreateThreadEx for External Checks | direct-syscall prologues (`lea r10,[rbp+slot]; xor r8d,r8d; syscall; test eax,eax; jns/js`) and the `mov eax,[rcx+disp]; lea r8,[rsp+0x30]; syscall` stub | `31 C0` (return `STATUS_SUCCESS`)
LoadLibrary | unique module-load interceptor prologue (`sub rsp,0x4B8` + XMM saves) | `C3` (`ret`)
Signature Check | `mov edx,1; mov r9d,1; call rax` followed by `test r8b,r8b` | `41 B0 01 90 90 90 90 90`
NtCreateSection Block | `xor r13d,r13d; test eax,0x100; je rel32` | `90 E9`
Whitelist Check | `test rax,rax; mov r10,[rbp+slot]; je rel32` | `90 E9`
Console Check | `cmp qword ptr [rax+0x10],0; movsx r8,r11w; setne [rcx+r8]` | `38 C9 90 90 90`
Yara Caller | SIMD argument setup followed by `call rdx` | `90 90`
Process Scan | `add r8,r13; xor eax,eax; call r10; clear TF` | `90 90 90`
Trampolines Integrity Check | `cmp rbx,[rbp+slot]; je +4; add rsp,0x10` and `cmp rdx,[rbp+slot]; movdqa; mov; je rel32` | `EB` and `90 E9`
Integrity Checks | `cmp [rbp+slot],reg` followed by `jne rel32`, grouped by the shared slot (`0x870`) | `90` x6
Static Checks | short `je/jne rel8` guarding an opaque stack/control-flow trap | `EB`

Static Checks detection is fully structural: the skipped block must decode to a
`push/pop`, `add/sub rsp`, `hlt`, `enter`, `popfq`, `pushfq`, `ud2`, `int3`, `ret imm16`
or the long epilogue trap, and the branch must be a real instruction boundary whose
flags come from a `cmp`/`test` (verified with Capstone EFLAGS detail). This rejects
`0xB997C7` (inside `lea rax,[rip+0x5b0174]`) and `0xDA25FD` (inside
`xor r14b,[r9+rax+0x50]`) from the supplied reference table.

For `version-43c2aca1168645f1` this finds **106 patch sites across 13 groups**:
1 Control Flow Guard, 1 Remap Check, 3 NtCreateThreadEx, 1 LoadLibrary,
1 Signature Check, 1 NtCreateSection Block, 1 Whitelist Check, 1 Console Check,
1 Yara Caller, 1 Process Scan, 2 Trampolines Integrity Check, 12 Integrity Checks and
80 Static Checks. All valid reference entries match; extras include `0xDA10FA`,
`0xBB5DD4` and 18 additional static trap guards.

### 4. Offset, structs, functions, FValues and executor output

`src/offset_scanner.cpp` + `src/extra_outputs.cpp`:

- **Function RVAs** — `src/signature_data.hpp` holds 268 wildcard signatures derived
  from the decrypted build (see `tools/gen_sigs.cpp`). They cover the original engine
  functions plus broad Luau coverage: `luaB_*`, `luaD_*`, `luaF_*`, `luaG_*`,
  `luaH_*`, `luaL_*`, `luaM_*`, `luaO_*`, `luaT_*`, `luaV_*`, `lua_newstate`,
  `lua_resume`, `lua_createtable`, `lua_error`, `buffer.*`, `string.*`, `bit32.*`,
  `vector.*`, `coroutine.*`, `os.*`, `utf8.*`, `debug.*`, `Task.*`, `Actor.*`,
  `Signals.*`, `RobloxThread.*`, `Instance.*`, `RbxTransport.*` and `Raknet.*`.
  Only signatures with a single `.text` match are accepted. This build resolves 264
  signature functions; the remaining 4 lie on still-encrypted pages.
- **Print offsets** — the F9 developer-console print is found structurally: the
  engine format string `"Invalid BrowserService Command %s"` is located in `.rdata`,
  its RIP-relative code xref is found, and the following `mov ecx,1..4; call rel32`
  gives `Misc.Print = 0x1DA7620` (`void Print(int type, const char* fmt, ...)`, the
  internal F9 console print). `luaB_print = 0x2511980` is resolved by signature;
  `Offsets::PrintLua` / `Offsets::Luau::luaB_print` and the Roblox wrapper
  `Roblox::Print` / `Roblox::LuaB_Print` are emitted.
- **Identity pointer** — `Identity::IdentityPointer` (`0x8A92608`) is found from
  `mov rcx,[rip+global]; call GetTlsPointer` xref histograms and confirmed against
  the live TLS descriptor's initializer, which stores the capability mask
  (`movabs rax, 0x803FFFFFFFFFFF00`) into the identity object.
- **Live FValues** — the scanner walks `.data` for `Luau::FValue<T>` nodes
  (`{value, dynamic, name, next, version}`), verifies the linked lists and the
  head-pointer globals, and dumps both lists into `fvalues.hpp`. This build yields:
  - `Luau::FValue<bool>::list` at RVA `0x92CCCA8`, 57 entries
  - `Luau::FValue<int>::list` at RVA `0x92CCCB0`, 17 entries
  `fvalues.hpp` contains the current values, dynamic flags, versions and names plus
  the `LuauFValueBool` / `LuauFValueInt` layouts.
- **`structs.hpp`** — emits C++ layouts for engine objects using detected offsets
  (`Instance`, `FakeDataModel`, `DataModel`, `ScriptContext`, `TaskScheduler`,
  `SchedulerJob`, `FastFlagsRegistry`/`Bucket`/`Node`/`Descriptor`, `IdentityTls`,
  `RobloxExtraSpace`, `GlobalState`, `ClassDescriptor`, `PropertyDescriptor`,
  `EventDescriptor`, `Connection`, `SignalSlot`, `ThreadRef`, `RenderStep`,
  `MsStdMapNode`, `Variant`, `ScriptThreadState`, ...) and Luau VM structures
  (`GCObject`, `TValue`, `TString`, `Udata`, `LuaTable`, `LuaNode`, `Closure`, `Proto`,
  `CallInfo`, `lua_State`, `LuaStateExtraSpace`, `LuaGlobalState`, `LuaBuffer`,
  `lua_Debug`, `LuaPage`, `LocVar`) with member offsets verified against VM call
  sites.
- **`functions.hpp` / `functions.csv`** — `functions.hpp` emits 268 named function
  entries grouped as nested `Functions::<namespace>::<name>` `REBASE(...)` constants.
  `functions.csv` lists every `.pdata` runtime function in the decrypted image
  (273,577 entries) with begin/end RVA, size and unwind RVA.
- **RTTI vtables** — `.rdata` scan for MSVC TypeDescriptors, CompleteObjectLocators
  and vtables (22,446 vtables). Used for `ScriptContextVTables`, `SlotVtableLua`,
  `SlotVtableLuaProtected` and `SlotVtableWait`.
- **Luau objects/guards** — `LuaNil`/`LuaDummy` by RIP-relative xref histogram over
  zero-filled `.rdata` targets; `OpcodeLookupTable` from the `luau_execute` VM body;
  `VmDefaultCaseA/B`, `FreeBlockFault/Frame`, `ResumeSite/Skip/Continue` from their
  byte patterns.
- **Live probes** — TaskScheduler (`Pointer`, job array/name offsets, frame slot),
  FastFlags registry (mask/buckets/node/descriptor layout), and
  FakeDataModel→DataModel→Instance (ClassDescriptor 0x18, Children 0x70, Parent 0x60).

### Current result for `version-43c2aca1168645f1`

- `offsets.hpp`: **502 fields resolved, 2 unresolved**:
  - `Events::FindDescriptor` (0x1DE98C0) — page remained encrypted.
  - `Reflection::SharedStringTag` — no reliable live/static anchor found yet.
  - The reference header's `Reflection::SharedStringFlag` and
    `Raknet::TransportRegistration` remain `NOT DETECTED` placeholders.
  - Newly resolved this run: `Misc.Print = 0x1DA7620`,
    `Misc.PrintLua = 0x2511980`, `Flags.FireProximityPrompt = 0x3B5B840`,
    `Identity.IdentityPointer = 0x8A92608`, `Misc.GetLuaStateForInstance = 0x2018BA0`,
    `FValues.BoolList = 0x92CCCA8`, `FValues.IntList = 0x92CCCB0`.
- `structs.hpp`: 42 structure layouts (engine + Luau VM).
- `functions.hpp`: 268 named function entries; `functions.csv`: 273,577 functions.
- `fvalues.hpp`: 57 bool and 17 int live Luau fast flags.
- `patches.hpp`: 106 patch sites across 13 groups.

Example key offsets in `out/version-43c2aca1168645f1/offsets.hpp`:
`OpcodeLookupTable = 0x77E8940`, `FreeBlockFault = 0x254CBD2`,
`VmDefaultCaseA/B = 0x2510EFF/0x250422B`, `ResumeSite = 0x20EB89B`,
`FakeDatamodelPOINTER = 0x940D250`, `TaskScheduler::Pointer = 0x939D8E8`,
`LuaAsyncVtable = 0x7565058`, `LuaSyncVtable = 0x75650F0`,
`Print = 0x1DA7620`, `PrintLua = 0x2511980`.

## Project layout

```
src/
  main.cpp                  CLI + pipeline orchestration
  decrypt_runtime.cpp       Unicorn-based runtime page decryptor (rbx_decrypt.exe)
  patch_scanner.{hpp,cpp}   Hyperion patch detector + patches.hpp/report emitters
  offset_scanner.{hpp,cpp}  offset detectors, schema, offsets.hpp/json emitters
  extra_outputs.cpp         print/identity/FValue detectors + structs.hpp,
                            functions.hpp, functions.csv, fvalues.hpp emitters
  signature_data.hpp        generated wildcard function signature catalog
  core/
    pe.{hpp,cpp}            flat PE image parsing, entropy, pattern scanning
    process.{hpp,cpp}       live process attach, module snapshot, hook resolution
    rtti.{hpp,cpp}          MSVC RTTI/vtable scanner
    disasm.{hpp,cpp}        Capstone wrapper + fast RIP-reference scanners
tools/
  gen_sigs.cpp              signature catalog generator (reference)
  scanpat.cpp               wildcard pattern scanner helper (reference)
third_party/
  unicorn/                  Unicorn 2.1.4 headers, import lib, DLL, license
  capstone/                 Capstone 5.0.6 headers, static lib, licenses
reference/ahh-main/         supplied reference tools (untouched)
```

## Limitations

- Decryption coverage depends on what pages the live client has decrypted; a fresh
  tray client leaves a larger fraction encrypted than a played client. Functions on
  still-encrypted pages remain unresolved (currently 4 signature functions, plus
  `Events.FindDescriptor` and `Reflection.SharedStringTag`).
- Some offsets are still layout-schema defaults rather than live-verified probes;
  after a major Roblox update those should be re-verified or turned into detectors.
- `FValues` values are a snapshot of the running client at dump time. List globals
  and nodes are discovered dynamically from `.data`; if no live client is running the
  lists are absent/`NOT DETECTED`.
- luau VM structure layouts follow the build's call-site-observed fields; verify
  rarely used members against a fresh dump after large Luau layout changes.
- The signature catalog was extracted from this build's decrypted image. Stable
  signatures carry across small updates; larger code changes require regenerating
  with `tools/gen_sigs.cpp` from a new decrypted image.
- Live probes require Roblox to be running at medium integrity or higher so
  `OpenProcess` and `ReadProcessMemory` succeed; no elevation is needed in the tested
  environment.

## Credits / licenses

- Runtime decryption and snapshotting approach based on the supplied
  `reference/ahh-main` (`decrypt_rbx.cpp`, `rblx_dumper.cpp`, `offset_dumper.cpp`).
- [Unicorn Engine](https://github.com/unicorn-engine/unicorn) 2.1.4 — GPLv2
  (`third_party/unicorn/COPYING`, `COPYING.LGPL2`).
- [Capstone](https://github.com/capstone-engine/capstone) 5.0.6 — BSD
  (`third_party/capstone/LICENSE.TXT`, `LICENSE_LLVM.TXT`).
