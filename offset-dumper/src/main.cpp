#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include "core/pe.hpp"
#include "core/process.hpp"
#include "core/rtti.hpp"
#include "offset_scanner.hpp"
#include "patch_scanner.hpp"

#include <windows.h>
#include <winver.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <process.h>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace rbx;

namespace {

const wchar_t* kRobloxExe = L"RobloxPlayerBeta.exe";
const wchar_t* kHyperionDll = L"RobloxPlayerBeta.dll";

std::string exe_dir() {
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return fs::path(buf).parent_path().string();
}

int run_and_wait(const fs::path& exe, const std::vector<fs::path>& args) {
    std::vector<std::wstring> storage;
    storage.push_back(exe.wstring());
    for (const auto& a : args) storage.push_back(a.wstring());
    std::vector<const wchar_t*> argv;
    argv.reserve(storage.size() + 1);
    for (const auto& s : storage) argv.push_back(s.c_str());
    argv.push_back(nullptr);
    return _wspawnv(_P_WAIT, exe.wstring().c_str(), argv.data());
}

std::string to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), len, nullptr, nullptr);
    return out;
}

std::wstring query_file_version(const std::wstring& path) {
    DWORD dummy = 0;
    const DWORD sz = GetFileVersionInfoSizeW(path.c_str(), &dummy);
    if (!sz) return {};
    std::vector<BYTE> buf(sz);
    if (!GetFileVersionInfoW(path.c_str(), 0, sz, buf.data())) return {};
    // Prefer the localized StringFileInfo FileVersion ("0.751.0.7511594"); the
    // binary VS_FIXEDFILEINFO field can differ for Roblox builds.
    struct LangCp { WORD lang; WORD cp; };
    LangCp* trans = nullptr;
    UINT tlen = 0;
    if (VerQueryValueW(buf.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<LPVOID*>(&trans), &tlen) &&
        trans && tlen >= sizeof(LangCp)) {
        wchar_t sub[128]{};
        swprintf(sub, 128, L"\\StringFileInfo\\%04x%04x\\FileVersion", trans[0].lang, trans[0].cp);
        wchar_t* val = nullptr;
        UINT vlen = 0;
        if (VerQueryValueW(buf.data(), sub, reinterpret_cast<LPVOID*>(&val), &vlen) && val && vlen) {
            std::wstring digits[4];
            int part = 0;
            for (const wchar_t* p = val; *p && *p != L'\0'; ++p) {
                if (*p >= L'0' && *p <= L'9') {
                    if (part < 4) digits[part].push_back(*p);
                } else if (!digits[part].empty()) {
                    if (part < 4) ++part;
                }
            }
            if (!digits[0].empty() && !digits[1].empty() && !digits[2].empty() && !digits[3].empty()) {
                std::wstring out = digits[0] + L"." + digits[1] + L"." + digits[2] + L"." + digits[3];
                return out;
            }
        }
    }
    VS_FIXEDFILEINFO* fi = nullptr;
    UINT len = 0;
    if (!VerQueryValueW(buf.data(), L"\\", reinterpret_cast<LPVOID*>(&fi), &len) || !fi || !len) return {};
    wchar_t out[64]{};
    swprintf(out, 64, L"%u.%u.%u.%u",
             static_cast<unsigned>(HIWORD(fi->dwFileVersionMS)), static_cast<unsigned>(LOWORD(fi->dwFileVersionMS)),
             static_cast<unsigned>(HIWORD(fi->dwFileVersionLS)), static_cast<unsigned>(LOWORD(fi->dwFileVersionLS)));
    return out;
}

void usage() {
    std::cout
        << "rbx-offset-dumper\n"
        << "Usage: dumper.exe [options]\n"
        << "  --pid <id>             Attach to a specific RobloxPlayerBeta.exe PID\n"
        << "  --out <dir>            Output root directory (default: out)\n"
        << "  --decrypted <path>     Use an existing decrypted flat PE image (skips dump+decrypt)\n"
        << "  --dll <path>           Use an existing on-disk RobloxPlayerBeta.dll for patch scanning\n"
        << "  --version <str>        Override version string (default: derived from install path)\n"
        << "  --client-version <str> Override Roblox client version (default: exe file version)\n"
        << "  --reuse-dumps          Reuse existing dump/*.dump.exe files\n"
        << "  --reuse-decrypted      Reuse existing decrypted image\n"
        << "  --skip-decrypt         Skip the decrypt step (requires an existing decrypted image)\n"
        << "  --patches-only         Only scan Hyperion patches\n"
        << "  --offsets-only         Only scan offsets (still needs a decrypted image)\n"
        << "  --dump-only            Dump live modules + KuedHandler report and stop\n"
        << "  --no-live              Do not query the live Roblox process for offsets\n"
        << "  --help                 Show this help\n";
}

}  // namespace

int main(int argc, char** argv) {
    uint32_t pid_arg = 0;
    fs::path out_root = "out";
    fs::path decrypted_arg;
    fs::path dll_arg;
    std::string version_arg;
    std::string client_version_arg;
    bool reuse_dumps = false;
    bool reuse_decrypted = false;
    bool skip_decrypt = false;
    bool patches_only = false;
    bool offsets_only = false;
    bool dump_only = false;
    bool no_live = false;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string { return (i + 1 < argc) ? argv[++i] : ""; };
        if (a == "--pid") pid_arg = static_cast<uint32_t>(std::stoul(next()));
        else if (a == "--out") out_root = next();
        else if (a == "--decrypted") decrypted_arg = next();
        else if (a == "--dll") dll_arg = next();
        else if (a == "--version") version_arg = next();
        else if (a == "--client-version") client_version_arg = next();
        else if (a == "--reuse-dumps") reuse_dumps = true;
        else if (a == "--reuse-decrypted") reuse_decrypted = true;
        else if (a == "--skip-decrypt") skip_decrypt = true;
        else if (a == "--patches-only") patches_only = true;
        else if (a == "--offsets-only") offsets_only = true;
        else if (a == "--dump-only") dump_only = true;
        else if (a == "--no-live") no_live = true;
        else if (a == "--help" || a == "-h") { usage(); return 0; }
        else { std::cerr << "unknown option: " << a << "\n"; usage(); return 1; }
    }

    // Attach to the live process (best-effort; not required for offline analysis).
    Process proc;
    uint32_t live_pid = 0;
    if (!no_live) {
        if (pid_arg) live_pid = pid_arg;
        if (live_pid) proc.open(live_pid);
        else proc.open_by_name(kRobloxExe, &live_pid);
        if (!proc.valid()) {
            std::cout << "[*] Live Roblox process not available";
            if (pid_arg) std::cout << " (PID " << pid_arg << ")";
            std::cout << "; continuing without live probes.\n";
        } else {
            std::cout << "[+] Attached to RobloxPlayerBeta.exe PID " << live_pid << "\n";
        }
    }

    std::optional<ModuleInfo> exe_mod, dll_mod;
    if (proc.valid()) {
        exe_mod = proc.find_module(kRobloxExe);
        if (!exe_mod) exe_mod = proc.main_module();
        dll_mod = proc.find_module(kHyperionDll);
    }

    std::string version = version_arg;
    if (version.empty() && exe_mod) {
        if (auto v = version_hash_from_path(exe_mod->path)) version = *v;
    }
    if (version.empty() && decrypted_arg.has_parent_path()) {
        if (auto v = version_hash_from_path(decrypted_arg.parent_path().string())) version = *v;
    }
    if (version.empty()) version = "unknown";

    std::string client_version = client_version_arg;
    if (client_version.empty()) {
        std::wstring exe_path;
        if (exe_mod && !exe_mod->path.empty() && fs::exists(exe_mod->path)) exe_path = fs::path(exe_mod->path).wstring();
        else if (version != "unknown") {
            wchar_t appdata[MAX_PATH]{};
            DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", appdata, MAX_PATH);
            if (n && n < MAX_PATH) {
                const fs::path installed = fs::path(appdata) / L"Roblox" / L"Versions" / fs::path(version) / L"RobloxPlayerBeta.exe";
                if (fs::exists(installed)) exe_path = installed.wstring();
            }
        }
        if (!exe_path.empty()) client_version = to_utf8(query_file_version(exe_path));
    }
    if (client_version.empty()) client_version = "unknown";

    const fs::path version_dir = out_root / version;
    const fs::path dump_dir = version_dir / "dump";
    std::error_code ec;
    fs::create_directories(version_dir, ec);
    if (!patches_only) fs::create_directories(dump_dir, ec);

    std::cout << "[*] Version: " << version << "\n";
    std::cout << "[*] Output : " << version_dir.string() << "\n";

    // -----------------------------------------------------------------------
    // 1. Runtime dump of the live modules + decrypt stage
    // -----------------------------------------------------------------------
    fs::path decrypted_path = decrypted_arg;
    fs::path exe_dump_path = dump_dir / "RobloxPlayerBeta.exe.dump.exe";
    fs::path dll_dump_path = dump_dir / "RobloxPlayerBeta.dll.dump.exe";
    fs::path report_path = dump_dir / "dump_report.txt";

    if (!patches_only && decrypted_path.empty()) {
        if (exe_mod && dll_mod && proc.valid()) {
            if (!(reuse_dumps && fs::exists(exe_dump_path) && fs::exists(dll_dump_path))) {
                DumpStats exe_stats, dll_stats;
                std::cout << "[*] Dumping RobloxPlayerBeta.exe image (" << exe_mod->size << " bytes)...\n";
                std::vector<uint8_t> exe_image, dll_image;
                if (!proc.dump_module_flat(*exe_mod, exe_image, &exe_stats)) {
                    std::cerr << "[!] Failed to dump main module\n";
                    return 1;
                }
                std::cout << "    pages: direct=" << exe_stats.direct << " unprotected=" << exe_stats.unprotected
                          << " failed=" << exe_stats.failed << " uncommitted=" << exe_stats.uncommitted << "\n";
                std::cout << "[*] Dumping RobloxPlayerBeta.dll image (" << dll_mod->size << " bytes)...\n";
                if (!proc.dump_module_flat(*dll_mod, dll_image, &dll_stats)) {
                    std::cerr << "[!] Failed to dump Hyperion module\n";
                    return 2;
                }
                std::cout << "    pages: direct=" << dll_stats.direct << " unprotected=" << dll_stats.unprotected
                          << " failed=" << dll_stats.failed << " uncommitted=" << dll_stats.uncommitted << "\n";
                if (!write_flat_pe_file(exe_dump_path.string(), exe_image) ||
                    !write_flat_pe_file(dll_dump_path.string(), dll_image)) {
                    std::cerr << "[!] Failed to write dumped module images\n";
                    return 3;
                }
            } else {
                std::cout << "[*] Reusing existing module dumps\n";
            }

            // Resolve the Hyperion KiUserExceptionDispatcher target RVA and write the report
            // consumed by rbx_decrypt.exe.
            std::ofstream rep(report_path, std::ios::binary | std::ios::trunc);
            rep << "Roblox Runtime Dump Report\n";
            rep << "Version: " << version << "\n";
            if (auto kued = proc.resolve_kued_handler_rva(*dll_mod); kued) {
                std::cout << "[+] KiUserExceptionDispatcher hook -> RobloxPlayerBeta.dll+0x"
                          << std::uppercase << std::hex << *kued << std::dec << "\n";
                rep << "\n=== KiUserExceptionDispatcher Hook ===\n";
                rep << " target=(RobloxPlayerBeta.dll+0x" << std::hex << std::uppercase << *kued << ")\n";
                rep.close();

                decrypted_path = dump_dir / "RobloxPlayerBeta.exe.decrypted.exe";
                if (dump_only) {
                    std::cout << "[+] dump-only requested; wrote " << dump_dir.string() << "\n";
                    return 0;
                }
                bool need_decrypt = true;
                if (reuse_decrypted && fs::exists(decrypted_path)) need_decrypt = false;
                if (skip_decrypt) need_decrypt = false;
                if (need_decrypt) {
                    const fs::path decrypt_exe = fs::path(exe_dir()) / "rbx_decrypt.exe";
                    if (!fs::exists(decrypt_exe)) {
                        std::cerr << "[!] rbx_decrypt.exe not found next to dumper.exe: "
                                  << decrypt_exe.string() << "\n";
                        return 4;
                    }
                    std::cout << "[*] Launching runtime decryptor (emulates Hyperion's page decryptor; "
                                 "this can take a few minutes)...\n";
                    const int rc = run_and_wait(decrypt_exe, {exe_dump_path, dll_dump_path, decrypted_path});
                    if (rc != 0) {
                        std::cerr << "[!] rbx_decrypt.exe failed with code " << rc << "\n";
                        return 5;
                    }
                } else {
                    std::cout << "[*] Reusing existing decrypted image: " << decrypted_path.string() << "\n";
                }
            } else {
                std::cerr << "[!] Failed to resolve KiUserExceptionDispatcher hook RVA\n";
                rep.close();
                if (decrypted_arg.empty()) return 6;
            }
        } else if (decrypted_arg.empty()) {
            std::cerr << "[!] Roblox is not running and no --decrypted image was supplied.\n";
            return 1;
        }
    }

    // -----------------------------------------------------------------------
    // 2. Hyperion patch table
    // -----------------------------------------------------------------------
    if (!offsets_only) {
        FlatImage dll_img;
        bool dll_loaded = false;
        std::string dll_source;
        if (!dll_arg.empty()) {
            dll_loaded = dll_img.load_mapped_pe_file(dll_arg.string());
            if (dll_loaded) dll_source = dll_arg.string();
        }
        if (!dll_loaded && dll_mod && !dll_mod->path.empty() && fs::exists(dll_mod->path)) {
            dll_loaded = dll_img.load_mapped_pe_file(dll_mod->path);
            if (dll_loaded) dll_source = dll_mod->path;
        }
        if (!dll_loaded && exe_mod && !exe_mod->path.empty()) {
            const fs::path sibling = fs::path(exe_mod->path).parent_path() / "RobloxPlayerBeta.dll";
            if (fs::exists(sibling)) {
                dll_loaded = dll_img.load_mapped_pe_file(sibling.string());
                if (dll_loaded) dll_source = sibling.string();
            }
        }
        if (dll_loaded) {
            const PatchScanResult pr = scan_hyperion_patches(dll_img, version);
            const fs::path patches_path = version_dir / "patches.hpp";
            if (!write_patches_header(patches_path.string(), pr)) {
                std::cerr << "[!] Failed to write " << patches_path.string() << "\n";
                return 7;
            }
            const fs::path report_path = version_dir / "patches_report.txt";
            if (!write_patches_report(report_path.string(), pr, dll_source)) {
                std::cerr << "[!] Failed to write " << report_path.string() << "\n";
                return 7;
            }
            std::cout << "[+] Patch scan: " << pr.total_entries() << " patch sites across "
                      << pr.groups.size() << " groups -> " << patches_path.string() << "\n";
            std::cout << "[+] Patch report: " << report_path.string() << "\n";
        } else {
            std::cerr << "[!] Unable to load RobloxPlayerBeta.dll for patch scanning"
                      << " (use --dll <path>)\n";
        }
    }
    if (patches_only) return 0;

    // -----------------------------------------------------------------------
    // 3. Offset scanning on the decrypted image + live process
    // -----------------------------------------------------------------------
    if (decrypted_path.empty() || !fs::exists(decrypted_path)) {
        std::cerr << "[!] Decrypted image not found: " << decrypted_path.string() << "\n";
        return 8;
    }

    FlatImage img;
    if (!img.load_flat_file(decrypted_path.string())) {
        std::cerr << "[!] Failed to parse decrypted flat PE: " << decrypted_path.string() << "\n";
        return 9;
    }
    int encrypted_pages = 0, total_pages = 0;
    if (const auto* text = img.section(".text")) {
        for (uint32_t rva = text->va; static_cast<uint64_t>(rva) + 0x1000 <= static_cast<uint64_t>(text->va) + text->vsize; rva += 0x1000) {
            ++total_pages;
            if (img.page_looks_encrypted(rva)) ++encrypted_pages;
        }
    }
    std::cout << "[*] Decrypted image: base=0x" << std::hex << img.image_base << std::dec
              << " .text pages=" << total_pages << " still_encrypted=" << encrypted_pages
              << " (" << (total_pages ? (100.0 * (total_pages - encrypted_pages) / total_pages) : 0.0)
              << "% decrypted) .pdata funcs=" << img.functions.size() << "\n";

    RttiDatabase rtti;
    rtti.scan(img);
    std::cout << "[+] RTTI database: " << rtti.vtables().size() << " vtables\n";

    OffsetScanContext ctx;
    ctx.img = &img;
    ctx.rtti = &rtti;
    ctx.proc = (proc.valid() && !no_live) ? &proc : nullptr;
    if (ctx.proc) {
        ctx.exe_mod = exe_mod ? &*exe_mod : nullptr;
        ctx.dll_mod = dll_mod ? &*dll_mod : nullptr;
    }
    ctx.version = version;

    const OffsetsResult offsets = scan_offsets(ctx);
    const fs::path header_path = version_dir / "offsets.hpp";
    const fs::path json_path = version_dir / "offsets.json";
    const fs::path off_report_path = version_dir / "offsets_report.txt";
    const fs::path structs_path = version_dir / "structs.hpp";
    const fs::path functions_path = version_dir / "functions.hpp";
    const fs::path functions_csv_path = version_dir / "functions.csv";
    const fs::path fvalues_path = version_dir / "fvalues.hpp";
    const fs::path executor_profile_path = version_dir / "executor_profile.hpp";
    int profile_missing = 0;

    if (!write_offsets_header(header_path.string(), offsets) ||
        !write_offsets_json(json_path.string(), offsets) ||
        !write_structs_header(structs_path.string(), offsets) ||
        !write_functions_header(functions_path.string(), offsets) ||
        !write_functions_csv(functions_csv_path.string(), img) ||
        !write_fvalues_header(fvalues_path.string(), offsets) ||
        !write_executor_profile_header(executor_profile_path.string(), offsets, client_version, &profile_missing)) {
        std::cerr << "[!] Failed to write dumper outputs\n";
        return 10;
    }
    if (profile_missing > 0)
        std::cout << "[!] Executor profile incomplete: " << profile_missing << " required field(s) missing -> "
                  << executor_profile_path.string() << "\n";
    else
        std::cout << "[+] Executor profile complete -> " << executor_profile_path.string() << "\n";
    {
        std::ofstream rep(off_report_path, std::ios::binary);
        rep << format_offsets_report(offsets);
    }

    int found = 0, missing = 0;
    for (const auto& [k, v] : offsets.fields) {
        if (v.found) ++found;
        else ++missing;
    }
    std::cout << "[+] Offset scan finished in " << std::fixed << std::setprecision(3)
              << offsets.scan_seconds << "s: " << found << " fields resolved, " << missing
              << " unresolved\n";
    if (offsets.has("Misc.Print")) {
        std::cout << "[+] F9 console Print: 0x" << std::uppercase << std::hex
                  << offsets.value("Misc.Print") << std::dec;
        if (offsets.has("Misc.PrintLua"))
            std::cout << " | Luau print(): 0x" << std::uppercase << std::hex
                      << offsets.value("Misc.PrintLua") << std::dec;
        std::cout << "\n";
    }
    for (const auto& l : offsets.fvalue_lists) {
        std::cout << "[+] FValue " << l.kind << " list: global=0x" << std::uppercase << std::hex
                  << l.global_rva << " head=0x" << l.head_rva << std::dec
                  << " entries=" << l.entries.size() << "\n";
    }
    std::cout << "[+] Wrote " << header_path.string() << "\n";
    std::cout << "[+] Wrote " << json_path.string() << "\n";
    std::cout << "[+] Wrote " << off_report_path.string() << "\n";
    std::cout << "[+] Wrote " << structs_path.string() << "\n";
    std::cout << "[+] Wrote " << functions_path.string() << "\n";
    std::cout << "[+] Wrote " << functions_csv_path.string() << "\n";
    std::cout << "[+] Wrote " << fvalues_path.string() << "\n";
    return 0;
}
