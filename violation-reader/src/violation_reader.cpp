// bewst.me Violation Reader - detects anti-cheat/detection artifacts for the
// Roblox client pinned in executor_profile.hpp.
#define NOMINMAX
#include <Windows.h>
#include <TlHelp32.h>
#include <shellapi.h>
#include <shlobj.h>
#include <winver.h>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <string>
#include <vector>
#include <map>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <iomanip>
#include <ctime>

#include "patches.hpp"
#include "executor_profile.hpp"

#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "version.lib")
#pragma comment(lib, "advapi32.lib")

namespace fs = std::filesystem;

// Pinned by the synced profile, so the reader, the patch table and the DLL can
// never disagree about which client they describe.
static const wchar_t* kExpectedVersion = Target::kVersion;
static const wchar_t* kExpectedFileVersion = Target::kRobloxVersion;
static const char* kToolName = "bewst.me Violation Reader";
static const char* kToolVersion = "1.0";

// ----------------------------------------------------------------------------
// String / time / JSON utilities
// ----------------------------------------------------------------------------
static std::string W2U(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}
static std::wstring U2W(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}
static std::string LowerAscii(std::string s) {
    for (auto& c : s) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s;
}
static std::wstring LowerW(std::wstring s) {
    for (auto& c : s) if (c >= L'A' && c <= L'Z') c = (wchar_t)(c - L'A' + L'a');
    return s;
}
static bool StartsWithW(const std::wstring& s, const std::wstring& p) {
    return s.size() >= p.size() && _wcsnicmp(s.c_str(), p.c_str(), p.size()) == 0;
}
static std::string JsonStr(const std::string& s) {
    std::string o = "\"";
    for (unsigned char c : s) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\b': o += "\\b"; break;
            case '\f': o += "\\f"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            default:
                if (c < 0x20) { char b[8]; snprintf(b, sizeof(b), "\\u%04x", c); o += b; }
                else o += (char)c;
        }
    }
    o += "\"";
    return o;
}
static std::string JsonW(const std::wstring& w) { return JsonStr(W2U(w)); }
static std::string HexU64(uint64_t v) {
    char b[32]; snprintf(b, sizeof(b), "0x%llX", (unsigned long long)v); return b;
}
static std::string HexBytes(const std::vector<uint8_t>& b) {
    static const char* h = "0123456789abcdef"; std::string s;
    for (uint8_t v : b) { s += h[v >> 4]; s += h[v & 15]; }
    return s;
}
static uint64_t FtToU64(const FILETIME& ft) {
    ULARGE_INTEGER u; u.LowPart = ft.dwLowDateTime; u.HighPart = ft.dwHighDateTime; return u.QuadPart;
}
static uint64_t NowFt() { FILETIME ft; GetSystemTimeAsFileTime(&ft); return FtToU64(ft); }
static std::string FtToIso(uint64_t ft) {
    if (!ft) return "";
    ULARGE_INTEGER u; u.QuadPart = ft; FILETIME f{u.LowPart, u.HighPart};
    SYSTEMTIME st{}; FileTimeToSystemTime(&f, &st);
    char b[40]; snprintf(b, sizeof(b), "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ",
                         st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    return b;
}
static std::wstring LocalAppData() {
    wchar_t buf[MAX_PATH]; if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, buf))) return buf;
    return L"";
}
static std::wstring TempDir() {
    wchar_t buf[MAX_PATH]; GetTempPathW(MAX_PATH, buf); return buf;
}
static std::wstring GetExePath() {
    wchar_t buf[MAX_PATH]; GetModuleFileNameW(nullptr, buf, MAX_PATH); return buf;
}

// ----------------------------------------------------------------------------
// Report data model
// ----------------------------------------------------------------------------
struct Finding {
    std::string id;
    std::string severity; // "violation", "warning", "info"
    std::string title;
    std::string detail;
    std::vector<std::string> evidence;
};
struct ModuleInfo {
    std::wstring name, path;
    uint64_t base = 0, size = 0;
    bool suspicious = false;
    std::wstring reason;
};
struct ThreadInfo {
    DWORD tid = 0;
    uint64_t start = 0;
    std::wstring module;
    bool suspicious = false;
    std::wstring reason;
};
struct ByfronReport {
    bool found = false;
    std::wstring moduleName;
    std::wstring modulePath;
    uint64_t moduleBase = 0;
    uint64_t sectionBase = 0;
    uint64_t sectionSize = 0;
    int pagesTotal = 0, pagesPrivate = 0, pagesImage = 0, pagesMapped = 0, pagesOther = 0;
    std::wstring memoryType; // dominant
    int patchesTotal = 0, patchesMatched = 0, patchesMismatched = 0;
    std::vector<std::string> mismatchDetails; // capped
    std::wstring error;
};
struct CrashReport {
    std::wstring directory;
    bool directoryFound = false;
    uint64_t since = 0;
    std::vector<std::wstring> newDumps;
    int filesScanned = 0;
    std::wstring error;
};
struct LogReport {
    bool found = false;
    std::wstring path;
    uint64_t modified = 0;
    int blockedDllCount = 0;
    int benignBlockedDllCount = 0;
    int flaggedBlockedDllCount = 0;
    std::vector<std::string> matches;
    std::wstring error;
};
struct TargetInfo {
    bool found = false;
    DWORD pid = 0;
    std::wstring name, path;
    uint64_t base = 0, size = 0;
    uint64_t startTime = 0; // FILETIME
    std::wstring fileVersion;
    bool pinnedPathMatch = false;
    bool versionMatch = false;
    bool simulated = false;
};
struct Report {
    bool selftest = false;
    bool simulatedViolation = false;
    bool watch = false;
    int iteration = 0;
    uint64_t timestampFt = 0;
    TargetInfo target;
    ByfronReport byfron;
    std::vector<ModuleInfo> modules;
    std::vector<ThreadInfo> threads;
    int threadCount = 0;
    CrashReport crashes;
    LogReport playerLog;
    std::vector<Finding> findings;
    int violations = 0, warnings = 0;
    int exitCode = 0;
    std::wstring fatalError;
};

// ----------------------------------------------------------------------------
// Win32 helpers
// ----------------------------------------------------------------------------
static DWORD FindRobloxPid() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe{ sizeof(pe) }; DWORD pid = 0;
    if (Process32FirstW(snap, &pe)) do {
        if (_wcsicmp(pe.szExeFile, L"RobloxPlayerBeta.exe") == 0) { pid = pe.th32ProcessID; break; }
    } while (Process32NextW(snap, &pe));
    CloseHandle(snap);
    return pid;
}
static uint64_t ProcessStartTime(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return 0;
    FILETIME c{}, e{}, k{}, u{}; uint64_t t = 0;
    if (GetProcessTimes(h, &c, &e, &k, &u)) t = FtToU64(c);
    CloseHandle(h); return t;
}
static std::wstring QueryProcessImagePath(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return L"";
    wchar_t buf[2048]; DWORD n = 2048;
    std::wstring out;
    if (QueryFullProcessImageNameW(h, 0, buf, &n)) out.assign(buf, n);
    CloseHandle(h); return out;
}
static std::wstring FileVersionString(const std::wstring& path) {
    DWORD dummy = 0; DWORD sz = GetFileVersionInfoSizeW(path.c_str(), &dummy);
    if (!sz) return L"";
    std::vector<uint8_t> buf(sz);
    if (!GetFileVersionInfoW(path.c_str(), 0, sz, buf.data())) return L"";
    // Prefer ProductVersion ("0.751.0.7511594") over the binary's FileVersion field.
    struct LangCp { WORD lang, cp; };
    LangCp* tr = nullptr; UINT trLen = 0;
    if (VerQueryValueW(buf.data(), L"\\VarFileInfo\\Translation", (LPVOID*)&tr, &trLen) && tr && trLen >= sizeof(LangCp)) {
        wchar_t key[96];
        swprintf(key, 96, L"\\StringFileInfo\\%04x%04x\\ProductVersion", tr[0].lang, tr[0].cp);
        void* pv = nullptr; UINT len = 0;
        if (VerQueryValueW(buf.data(), key, &pv, &len) && pv && len > 0) {
            std::wstring s((const wchar_t*)pv);
            while (!s.empty() && (s.back() == L'\0' || s.back() == L' ')) s.pop_back();
            // Some Roblox resources use "0, 751, 0, 7511594"; normalize commas/spaces.
            for (auto& c : s) { if (c == L',') c = L'.'; }
            std::wstring norm; for (wchar_t c : s) if (c != L' ') norm += c;
            while (norm.find(L"..") != std::wstring::npos) norm.replace(norm.find(L".."), 2, L".");
            if (!norm.empty()) return norm;
        }
    }
    VS_FIXEDFILEINFO* fi = nullptr; UINT len = 0;
    if (!VerQueryValueW(buf.data(), L"\\", (LPVOID*)&fi, &len) || !fi) return L"";
    wchar_t s[64];
    swprintf(s, 64, L"%u.%u.%u.%u", HIWORD(fi->dwFileVersionMS), LOWORD(fi->dwFileVersionMS),
             HIWORD(fi->dwFileVersionLS), LOWORD(fi->dwFileVersionLS));
    return s;
}
static bool IsTrustedModulePath(const std::wstring& path) {
    std::wstring low = LowerW(path);
    wchar_t win[MAX_PATH]; if (GetWindowsDirectoryW(win, MAX_PATH)) {
        std::wstring w = LowerW(win);
        if (StartsWithW(low, w + L"\\")) return true;
    }
    wchar_t pf[MAX_PATH]; if (GetEnvironmentVariableW(L"ProgramFiles", pf, MAX_PATH)) {
        std::wstring w = LowerW(pf);
        if (StartsWithW(low, w + L"\\")) return true;
    }
    wchar_t pf86[MAX_PATH]; if (GetEnvironmentVariableW(L"ProgramFiles(x86)", pf86, MAX_PATH)) {
        std::wstring w = LowerW(pf86);
        if (StartsWithW(low, w + L"\\")) return true;
    }
    std::wstring lad = LowerW(LocalAppData());
    if (!lad.empty() && StartsWithW(low, lad + L"\\roblox\\versions\\")) return true;
    // Roblox bootstrapper/logs/resources under LOCALAPPDATA\Roblox are normal images too.
    if (!lad.empty() && StartsWithW(low, lad + L"\\roblox\\")) return true;
    return false;
}
static std::vector<ModuleInfo> EnumModules(DWORD pid) {
    std::vector<ModuleInfo> out;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snap == INVALID_HANDLE_VALUE) return out;
    MODULEENTRY32W me{ sizeof(me) };
    if (Module32FirstW(snap, &me)) do {
        ModuleInfo m;
        m.name = me.szModule;
        m.path = me.szExePath;
        m.base = (uint64_t)me.modBaseAddr;
        m.size = (uint64_t)me.modBaseSize;
        std::wstring low = LowerW(m.name);
        bool nameHit = low.find(L"executor") != std::wstring::npos || low.find(L"bewst.me") != std::wstring::npos ||
                       low.find(L"cheat") != std::wstring::npos || low.find(L"inject") != std::wstring::npos;
        bool trusted = IsTrustedModulePath(m.path);
        m.suspicious = nameHit || !trusted;
        if (nameHit) m.reason = L"module name matches executor/injected-module pattern";
        else if (!trusted) m.reason = L"module loaded from non-Roblox/non-Windows path";
        out.push_back(std::move(m));
    } while (Module32NextW(snap, &me));
    CloseHandle(snap);
    return out;
}
typedef NTSTATUS (NTAPI *NtQueryInformationThread_t)(HANDLE, ULONG, PVOID, ULONG, PULONG);
static void EnumThreads(DWORD pid, HANDLE hProc, const std::vector<ModuleInfo>& mods, std::vector<ThreadInfo>& out) {
    static NtQueryInformationThread_t qit = (NtQueryInformationThread_t)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread");
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    THREADENTRY32 te{ sizeof(te) };
    if (Thread32First(snap, &te)) do {
        if (te.th32OwnerProcessID != pid) continue;
        ThreadInfo ti; ti.tid = te.th32ThreadID;
        HANDLE ht = OpenThread(THREAD_QUERY_LIMITED_INFORMATION | THREAD_QUERY_INFORMATION, FALSE, ti.tid);
        if (ht) {
            if (qit) qit(ht, 9 /* ThreadQuerySetWin32StartAddress */, &ti.start, sizeof(ti.start), nullptr);
            CloseHandle(ht);
        }
        const ModuleInfo* owner = nullptr;
        for (auto& m : mods) {
            if (ti.start >= m.base && ti.start < m.base + m.size) { owner = &m; break; }
        }
        if (owner) {
            ti.module = owner->name;
            if (owner->suspicious) {
                ti.suspicious = true;
                ti.reason = L"thread starts in suspicious module " + owner->name;
            }
        } else if (ti.start != 0 && hProc) {
            MEMORY_BASIC_INFORMATION mbi{};
            bool unbacked = false;
            if (VirtualQueryEx(hProc, (void*)ti.start, &mbi, sizeof(mbi)) == sizeof(mbi)) {
                if (mbi.Type != MEM_IMAGE && mbi.State == MEM_COMMIT) unbacked = true;
                else if (mbi.Type == MEM_IMAGE) {
                    // Image not in module list snapshot - find path from mapped image name later; treat as benign image.
                }
            } else unbacked = true;
            if (unbacked) { ti.suspicious = true; ti.reason = L"thread start address is not backed by an image module"; }
        }
        if (ti.start != 0) out.push_back(std::move(ti));
    } while (Thread32Next(snap, &te));
    CloseHandle(snap);
}

// ----------------------------------------------------------------------------
// PE parsing + .byfron / patch verification
// ----------------------------------------------------------------------------
struct PeSection { std::string name; uint32_t va = 0, vsize = 0, raw = 0, rsize = 0; };
static bool ReadPeSections(const std::wstring& path, std::vector<PeSection>& out, std::wstring& err) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) { err = L"cannot open PE file"; return false; }
    auto readAt = [&](uint64_t off, void* dst, DWORD n) -> bool {
        LARGE_INTEGER li; li.QuadPart = (LONGLONG)off; if (!SetFilePointerEx(f, li, nullptr, FILE_BEGIN)) return false;
        DWORD got = 0; return ReadFile(f, dst, n, &got, nullptr) && got == n;
    };
    IMAGE_DOS_HEADER dos{};
    if (!readAt(0, &dos, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE) { CloseHandle(f); err = L"bad DOS header"; return false; }
    IMAGE_NT_HEADERS64 nt{};
    if (!readAt((uint64_t)dos.e_lfanew, &nt, sizeof(nt)) || nt.Signature != IMAGE_NT_SIGNATURE) { CloseHandle(f); err = L"bad NT header"; return false; }
    const int maxSec = 256;
    int n = nt.FileHeader.NumberOfSections; if (n < 0 || n > maxSec) n = maxSec;
    std::vector<IMAGE_SECTION_HEADER> sh(n);
    uint64_t shOff = (uint64_t)dos.e_lfanew + 4 + sizeof(IMAGE_FILE_HEADER) + nt.FileHeader.SizeOfOptionalHeader;
    if (!readAt(shOff, sh.data(), (DWORD)(n * sizeof(IMAGE_SECTION_HEADER)))) { CloseHandle(f); err = L"cannot read section headers"; return false; }
    CloseHandle(f);
    for (auto& s : sh) {
        PeSection ps; char nm[9]{}; memcpy(nm, s.Name, 8); ps.name = nm;
        ps.va = s.VirtualAddress; ps.vsize = s.Misc.VirtualSize; ps.raw = s.PointerToRawData; ps.rsize = s.SizeOfRawData;
        out.push_back(ps);
    }
    return true;
}
static uint64_t AlignUp64(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }
static const wchar_t* MemTypeName(DWORD t) {
    switch (t) {
        case MEM_IMAGE: return L"MEM_IMAGE";
        case MEM_MAPPED: return L"MEM_MAPPED";
        case MEM_PRIVATE: return L"MEM_PRIVATE";
        default: return L"MEM_UNKNOWN";
    }
}
static void AnalyzeByfron(HANDLE hProc, const std::vector<ModuleInfo>& mods, ByfronReport& rep) {
    const ModuleInfo* dll = nullptr;
    for (auto& m : mods) if (_wcsicmp(m.name.c_str(), L"RobloxPlayerBeta.dll") == 0) { dll = &m; break; }
    if (!dll) { rep.error = L"RobloxPlayerBeta.dll is not loaded in the target process"; return; }
    rep.moduleName = dll->name; rep.modulePath = dll->path; rep.moduleBase = dll->base;
    std::vector<PeSection> secs; std::wstring err;
    if (!ReadPeSections(dll->path, secs, err)) { rep.error = L"PE parse failed: " + err; return; }
    const PeSection* bf = nullptr;
    for (auto& s : secs) if (s.name == ".byfron") { bf = &s; break; }
    if (!bf) { rep.error = L".byfron section not found in RobloxPlayerBeta.dll"; return; }
    rep.found = true;
    rep.sectionBase = dll->base + (bf->va & ~0xFFFULL);
    rep.sectionSize = AlignUp64(bf->vsize ? bf->vsize : bf->rsize, 0x1000);
    if (!rep.sectionSize) { rep.error = L".byfron section has zero size"; return; }
    uint64_t pages = (rep.sectionSize + 0xFFF) / 0x1000;
    for (uint64_t p = 0; p < pages; ++p) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!hProc || VirtualQueryEx(hProc, (void*)(rep.sectionBase + p * 0x1000), &mbi, sizeof(mbi)) != sizeof(mbi)) {
            rep.pagesTotal++; rep.pagesOther++; continue;
        }
        rep.pagesTotal++;
        switch (mbi.Type) {
            case MEM_PRIVATE: rep.pagesPrivate++; break;
            case MEM_IMAGE: rep.pagesImage++; break;
            case MEM_MAPPED: rep.pagesMapped++; break;
            default: rep.pagesOther++; break;
        }
    }
    // A clean client maps .byfron as MEM_MAPPED (or MEM_IMAGE); the injector's
    // VirtualAllocEx remap turns it into MEM_PRIVATE.
    int baseline = rep.pagesImage + rep.pagesMapped;
    if (rep.pagesPrivate >= baseline && rep.pagesPrivate >= rep.pagesOther) rep.memoryType = L"MEM_PRIVATE";
    else if (rep.pagesMapped >= rep.pagesImage && rep.pagesMapped >= rep.pagesOther) rep.memoryType = L"MEM_MAPPED";
    else if (rep.pagesImage >= rep.pagesMapped && rep.pagesImage >= rep.pagesOther) rep.memoryType = L"MEM_IMAGE";
    else rep.memoryType = L"MEM_OTHER";
    rep.patchesTotal = (int)(sizeof(Patches) / sizeof(Patches[0]));
    for (auto& p : Patches) {
        if (!hProc) { rep.patchesMismatched++; continue; }
        std::vector<uint8_t> actual(p.patch.size(), 0);
        SIZE_T got = 0;
        BOOL ok = ReadProcessMemory(hProc, (void*)(dll->base + p.rva), actual.data(), actual.size(), &got);
        if (ok && got == actual.size() && memcmp(actual.data(), p.patch.data(), p.patch.size()) == 0) {
            rep.patchesMatched++;
        } else {
            rep.patchesMismatched++;
            if (rep.mismatchDetails.size() < 24) {
                char b[96]; snprintf(b, sizeof(b), "rva=0x%llX expected=%s actual=%s", (unsigned long long)p.rva,
                                     HexBytes(p.patch).c_str(), (ok && got == actual.size()) ? HexBytes(actual).c_str() : "<unreadable>");
                rep.mismatchDetails.push_back(b);
            }
        }
    }
}

// ----------------------------------------------------------------------------
// Crash dumps / Player log
// ----------------------------------------------------------------------------
static void AnalyzeCrashDumps(const std::wstring& dir, uint64_t sinceFt, CrashReport& rep) {
    rep.directory = dir; rep.since = sinceFt;
    std::error_code ec;
    if (!fs::is_directory(fs::path(dir), ec)) { rep.error = L"crash dump directory not found"; return; }
    rep.directoryFound = true;
    struct Entry { uint64_t ft; std::wstring name; };
    std::vector<Entry> found;
    for (auto& de : fs::directory_iterator(fs::path(dir), ec)) {
        if (!de.is_regular_file(ec)) continue;
        std::wstring ext = LowerW(de.path().extension().wstring());
        if (ext != L".dmp" && ext != L".mdmp") continue;
        rep.filesScanned++;
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (!GetFileAttributesExW(de.path().c_str(), GetFileExInfoStandard, &fad)) continue;
        uint64_t ft = FtToU64(fad.ftLastWriteTime);
        if (sinceFt && ft >= sinceFt) found.push_back({ ft, de.path().filename().wstring() });
    }
    std::sort(found.begin(), found.end(), [](const Entry& a, const Entry& b) { return a.ft > b.ft; });
    for (auto& e : found) if (rep.newDumps.size() < 32) rep.newDumps.push_back(e.name);
}
static bool IsPlayerLogName(const std::wstring& name) {
    std::wstring low = LowerW(name);
    if (low.find(L"_player_") == std::wstring::npos) return false;
    if (low.find(L"crashhandler") != std::wstring::npos) return false;
    if (low.size() < 9 || low.compare(low.size() - 9, 9, L"_last.log") != 0) return false;
    return true;
}
static std::wstring FindLatestPlayerLog() {
    std::wstring dir = LocalAppData() + L"\\Roblox\\logs";
    std::error_code ec; std::wstring best; uint64_t bestFt = 0;
    if (!fs::is_directory(fs::path(dir), ec)) return best;
    for (auto& de : fs::directory_iterator(fs::path(dir), ec)) {
        if (!de.is_regular_file(ec)) continue;
        std::wstring name = de.path().filename().wstring();
        if (!IsPlayerLogName(name)) continue;
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (!GetFileAttributesExW(de.path().c_str(), GetFileExInfoStandard, &fad)) continue;
        uint64_t ft = FtToU64(fad.ftLastWriteTime);
        // Prefer target-version logs; fall back to any player log if none match.
        bool targetLog = name.find(kExpectedFileVersion) != std::wstring::npos;
        static bool haveTargetLog = false;
        if (targetLog || !haveTargetLog) {
            if (targetLog) haveTargetLog = true;
            if (ft > bestFt) { bestFt = ft; best = de.path().wstring(); }
        }
    }
    return best;
}
static void AnalyzePlayerLogFile(const std::wstring& path, LogReport& rep) {
    if (path.empty()) { rep.error = L"no Player log found"; return; }
    rep.path = path;
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) rep.modified = FtToU64(fad.ftLastWriteTime);
    std::ifstream f(fs::path(path), std::ios::binary);
    if (!f) { rep.error = L"cannot open Player log"; return; }
    rep.found = true;
    std::string line; int lineNo = 0;
    while (std::getline(f, line)) {
        ++lineNo;
        if (line.size() > 8192) line.resize(8192);
        std::string low = LowerAscii(line);
        bool hit = low.find("blocked dll") != std::string::npos || low.find("blockeddll") != std::string::npos ||
                   low.find("blocked_dll") != std::string::npos || low.find("blocked module") != std::string::npos;
        if (hit) {
            rep.blockedDllCount++;
            // Roblox routinely blocks GPU-overlay/capture DLLs (e.g. NVIDIA ShadowPlay);
            // those are benign, not an executor detection. Only non-benign hits flag.
            bool benign = low.find("nvspcap") != std::string::npos || low.find("nvcapture") != std::string::npos ||
                          low.find("discordhook") != std::string::npos || low.find("rtss") != std::string::npos ||
                          low.find("gamebar") != std::string::npos || low.find("overlay") != std::string::npos;
            if (benign) rep.benignBlockedDllCount++; else rep.flaggedBlockedDllCount++;
            if (rep.matches.size() < 16) {
                // Trim to printable ASCII to keep JSON sane.
                std::string clean;
                for (unsigned char c : line) clean += (c >= 0x20 && c < 0x7f) ? (char)c : ' ';
                size_t a = clean.find_first_not_of(' '); if (a == std::string::npos) a = 0;
                size_t b = clean.find_last_not_of(' '); clean = (b == std::string::npos) ? "" : clean.substr(a, b - a + 1);
                rep.matches.push_back("line " + std::to_string(lineNo) + ": " + clean);
            }
        }
    }
}

// ----------------------------------------------------------------------------
// Collector
// ----------------------------------------------------------------------------
static void AddFinding(Report& r, const std::string& id, const std::string& severity, const std::string& title,
                       const std::string& detail, const std::vector<std::string>& evidence = {}) {
    Finding f; f.id = id; f.severity = severity; f.title = title; f.detail = detail; f.evidence = evidence;
    r.findings.push_back(std::move(f));
}
static void BuildFindings(Report& r) {
    r.findings.clear();
    if (r.target.found && !r.target.versionMatch && !r.target.simulated) {
        AddFinding(r, "target_version_mismatch", "warning", "Target is not the pinned Roblox build",
                   "Expected " + W2U(kExpectedFileVersion) + " (" + W2U(kExpectedVersion) + "), found " +
                   W2U(r.target.fileVersion.empty() ? L"unknown" : r.target.fileVersion),
                   { "path=" + W2U(r.target.path) });
    }
    if (r.byfron.found) {
        if (r.byfron.pagesPrivate > 0) {
            AddFinding(r, "byfron_private_remap", "violation", ".byfron remapped into private memory",
                       "RobloxPlayerBeta.dll .byfron has MEM_PRIVATE pages (" + std::to_string(r.byfron.pagesPrivate) + "/" +
                       std::to_string(r.byfron.pagesTotal) + "); a clean client maps this section as MEM_MAPPED/MEM_IMAGE.",
                       { "module=" + W2U(r.byfron.modulePath), "sectionBase=" + HexU64(r.byfron.sectionBase),
                         "sectionSize=" + HexU64(r.byfron.sectionSize), "memoryType=" + W2U(r.byfron.memoryType) });
        }
        if (r.byfron.patchesMatched > 0) {
            AddFinding(r, "byfron_patches_applied", "violation", "Hyperion .byfron patch bytes detected",
                       std::to_string(r.byfron.patchesMatched) + "/" + std::to_string(r.byfron.patchesTotal) +
                       " expected patch sites match the injected patch table (" + std::to_string(r.byfron.patchesMismatched) + " mismatched).",
                       { "patchesMatched=" + std::to_string(r.byfron.patchesMatched),
                         "patchesTotal=" + std::to_string(r.byfron.patchesTotal),
                         "patchesMismatched=" + std::to_string(r.byfron.patchesMismatched) });
        } else if (r.byfron.pagesPrivate > 0) {
            AddFinding(r, "byfron_private_remap_patches_missing", "warning", "Private .byfron remap without matching patch bytes",
                       "The .byfron pages are private but the expected patch table did not match; the section was still altered.",
                       { "patchesMatched=0", "patchesTotal=" + std::to_string(r.byfron.patchesTotal) });
        }
    } else if (!r.byfron.error.empty() && r.target.found && !r.target.simulated) {
        AddFinding(r, "byfron_check_unavailable", "warning", "Could not inspect .byfron", W2U(r.byfron.error));
    }
    for (auto& m : r.modules) {
        if (!m.suspicious) continue;
        AddFinding(r, "suspicious_module", "violation", "Suspicious module loaded in target process",
                   W2U(m.name) + " at " + HexU64(m.base) + ": " + W2U(m.reason),
                   { "module=" + W2U(m.path), "base=" + HexU64(m.base), "size=" + HexU64(m.size) });
    }
    for (auto& t : r.threads) {
        if (!t.suspicious) continue;
        AddFinding(r, "suspicious_thread", "violation", "Suspicious thread in target process",
                   "Thread " + std::to_string(t.tid) + " start=" + HexU64(t.start) + ": " + W2U(t.reason),
                   { "tid=" + std::to_string(t.tid), "start=" + HexU64(t.start), "module=" + W2U(t.module) });
    }
    if (!r.crashes.newDumps.empty()) {
        std::vector<std::string> ev; ev.push_back("directory=" + W2U(r.crashes.directory));
        for (auto& n : r.crashes.newDumps) if (ev.size() < 12) ev.push_back("dump=" + W2U(n));
        AddFinding(r, "crash_dump_created", "violation", "New Roblox crash dump detected",
                   std::to_string(r.crashes.newDumps.size()) + " crash dump(s) written since the target process started.",
                   ev);
    }
    if (r.playerLog.flaggedBlockedDllCount > 0) {
        std::vector<std::string> ev; ev.push_back("log=" + W2U(r.playerLog.path));
        for (auto& s : r.playerLog.matches) if (ev.size() < 8) ev.push_back(s);
        AddFinding(r, "player_log_blocked_dll", "violation", "Player log reports a Blocked DLL",
                   std::to_string(r.playerLog.flaggedBlockedDllCount) + " suspicious 'Blocked DLL' line(s) found in the Roblox Player log (" +
                   std::to_string(r.playerLog.benignBlockedDllCount) + " benign overlay block(s) ignored).",
                   ev);
    }
    r.violations = 0; r.warnings = 0;
    for (auto& f : r.findings) {
        if (f.severity == "violation") r.violations++;
        else if (f.severity == "warning") r.warnings++;
    }
}
static bool CollectLive(Report& r, DWORD requestedPid, const std::wstring& crashDirOverride, const std::wstring& logOverride, std::wstring& err) {
    r = Report{};
    r.timestampFt = NowFt();
    DWORD pid = requestedPid ? requestedPid : FindRobloxPid();
    if (!pid) { r.fatalError = L"RobloxPlayerBeta.exe is not running"; r.exitCode = 2; return false; }
    r.target.found = true; r.target.pid = pid;
    r.target.path = QueryProcessImagePath(pid);
    if (r.target.path.empty()) { err = L"cannot query target image path"; r.exitCode = 2; return false; }
    {
        size_t p = r.target.path.find_last_of(L"\\/");
        r.target.name = p == std::wstring::npos ? r.target.path : r.target.path.substr(p + 1);
    }
    r.target.startTime = ProcessStartTime(pid);
    r.target.fileVersion = FileVersionString(r.target.path);
    std::wstring lowPath = LowerW(r.target.path);
    r.target.pinnedPathMatch = lowPath.find(LowerW(kExpectedVersion)) != std::wstring::npos;
    r.target.versionMatch = r.target.pinnedPathMatch || r.target.fileVersion == kExpectedFileVersion;

    std::vector<ModuleInfo> mods = EnumModules(pid);
    r.modules = mods;
    for (auto& m : mods) if (_wcsicmp(m.name.c_str(), L"RobloxPlayerBeta.exe") == 0) { r.target.base = m.base; r.target.size = m.size; }

    HANDLE h = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid);
    AnalyzeByfron(h, mods, r.byfron);
    EnumThreads(pid, h, mods, r.threads);
    r.threadCount = (int)r.threads.size();
    if (h) CloseHandle(h);

    std::wstring crashDir = crashDirOverride.empty() ? (LocalAppData() + L"\\Roblox\\logs\\crashes\\reports") : crashDirOverride;
    AnalyzeCrashDumps(crashDir, r.target.startTime, r.crashes);
    std::wstring logPath = logOverride.empty() ? FindLatestPlayerLog() : logOverride;
    AnalyzePlayerLogFile(logPath, r.playerLog);
    BuildFindings(r);
    r.exitCode = r.violations > 0 ? 1 : 0;
    return true;
}

// ----------------------------------------------------------------------------
// JSON serialization
// ----------------------------------------------------------------------------
static void JsonStringArray(std::ostream& os, const std::vector<std::string>& v) {
    os << "[";
    for (size_t i = 0; i < v.size(); ++i) { if (i) os << ","; os << JsonStr(v[i]); }
    os << "]";
}
static void WriteJson(std::ostream& os, const Report& r, bool compact) {
    auto I = [&](int n) { if (!compact) for (int i = 0; i < n; ++i) os << "  "; };
    auto NL = [&]() { if (!compact) os << "\n"; };
    auto SEP = [&](bool& first) { if (!first) os << ","; first = false; NL(); };
    os << "{"; NL();
    bool first = true;
    SEP(first); I(1); os << "\"tool\":" << JsonStr(kToolName) << ",\"version\":" << JsonStr(kToolVersion);
    SEP(first); I(1); os << "\"timestamp\":" << JsonStr(FtToIso(r.timestampFt));
    if (r.selftest) { SEP(first); I(1); os << "\"selftest\":true,\"simulated_violation\":" << (r.simulatedViolation ? "true" : "false"); }
    if (r.watch) { SEP(first); I(1); os << "\"watch\":true,\"iteration\":" << r.iteration; }
    SEP(first); I(1); os << "\"target\":{"
        << "\"found\":" << (r.target.found ? "true" : "false")
        << ",\"simulated\":" << (r.target.simulated ? "true" : "false")
        << ",\"pid\":" << r.target.pid
        << ",\"name\":" << JsonW(r.target.name)
        << ",\"path\":" << JsonW(r.target.path)
        << ",\"base\":" << JsonStr(HexU64(r.target.base))
        << ",\"size\":" << r.target.size
        << ",\"version\":" << JsonW(r.target.fileVersion)
        << ",\"expectedVersion\":" << JsonStr(W2U(kExpectedVersion))
        << ",\"pinnedPathMatch\":" << (r.target.pinnedPathMatch ? "true" : "false")
        << ",\"versionMatch\":" << (r.target.versionMatch ? "true" : "false")
        << ",\"startTime\":" << JsonStr(FtToIso(r.target.startTime))
        << "}";
    SEP(first); I(1); os << "\"checks\":{"; NL();
    bool cf = true;
    SEP(cf); I(2); os << "\"byfron\":{\"found\":" << (r.byfron.found ? "true" : "false")
        << ",\"module\":" << JsonW(r.byfron.moduleName)
        << ",\"modulePath\":" << JsonW(r.byfron.modulePath)
        << ",\"moduleBase\":" << JsonStr(HexU64(r.byfron.moduleBase))
        << ",\"sectionBase\":" << JsonStr(HexU64(r.byfron.sectionBase))
        << ",\"sectionSize\":" << r.byfron.sectionSize
        << ",\"pagesTotal\":" << r.byfron.pagesTotal
        << ",\"pagesPrivate\":" << r.byfron.pagesPrivate
        << ",\"pagesImage\":" << r.byfron.pagesImage
        << ",\"pagesMapped\":" << r.byfron.pagesMapped
        << ",\"pagesOther\":" << r.byfron.pagesOther
        << ",\"memoryType\":" << JsonW(r.byfron.memoryType)
        << ",\"patchesTotal\":" << r.byfron.patchesTotal
        << ",\"patchesMatched\":" << r.byfron.patchesMatched
        << ",\"patchesMismatched\":" << r.byfron.patchesMismatched
        << ",\"mismatches\":";
    JsonStringArray(os, r.byfron.mismatchDetails);
    os << ",\"error\":" << JsonW(r.byfron.error) << "}";
    SEP(cf); I(2); os << "\"modules\":{\"total\":" << r.modules.size() << ",\"suspicious\":[";
    bool f2 = true;
    for (auto& m : r.modules) if (m.suspicious) {
        if (!f2) os << ","; f2 = false;
        os << "{\"name\":" << JsonW(m.name) << ",\"path\":" << JsonW(m.path) << ",\"base\":" << JsonStr(HexU64(m.base))
           << ",\"size\":" << m.size << ",\"reason\":" << JsonW(m.reason) << "}";
    }
    os << "]}";
    SEP(cf); I(2); os << "\"threads\":{\"total\":" << r.threadCount << ",\"suspicious\":[";
    f2 = true;
    for (auto& t : r.threads) if (t.suspicious) {
        if (!f2) os << ","; f2 = false;
        os << "{\"tid\":" << t.tid << ",\"start\":" << JsonStr(HexU64(t.start)) << ",\"module\":" << JsonW(t.module)
           << ",\"reason\":" << JsonW(t.reason) << "}";
    }
    os << "]}";
    SEP(cf); I(2); os << "\"crashDumps\":{\"directory\":" << JsonW(r.crashes.directory)
        << ",\"directoryFound\":" << (r.crashes.directoryFound ? "true" : "false")
        << ",\"since\":" << JsonStr(FtToIso(r.crashes.since))
        << ",\"filesScanned\":" << r.crashes.filesScanned
        << ",\"newCount\":" << r.crashes.newDumps.size() << ",\"newDumps\":[";
    for (size_t i = 0; i < r.crashes.newDumps.size(); ++i) { if (i) os << ","; os << JsonW(r.crashes.newDumps[i]); }
    os << "],\"error\":" << JsonW(r.crashes.error) << "}";
    SEP(cf); I(2); os << "\"playerLog\":{\"found\":" << (r.playerLog.found ? "true" : "false")
        << ",\"path\":" << JsonW(r.playerLog.path)
        << ",\"modified\":" << JsonStr(FtToIso(r.playerLog.modified))
        << ",\"blockedDllCount\":" << r.playerLog.blockedDllCount
        << ",\"benignBlockedDllCount\":" << r.playerLog.benignBlockedDllCount
        << ",\"flaggedBlockedDllCount\":" << r.playerLog.flaggedBlockedDllCount
        << ",\"matches\":";
    JsonStringArray(os, r.playerLog.matches);
    os << ",\"error\":" << JsonW(r.playerLog.error) << "}";
    NL(); I(1); os << "}";
    SEP(first); I(1); os << "\"findings\":[";
    for (size_t i = 0; i < r.findings.size(); ++i) {
        auto& f = r.findings[i];
        if (i) os << ",";
        if (!compact) { NL(); I(2); }
        os << "{\"id\":" << JsonStr(f.id) << ",\"severity\":" << JsonStr(f.severity)
           << ",\"title\":" << JsonStr(f.title) << ",\"detail\":" << JsonStr(f.detail) << ",\"evidence\":";
        JsonStringArray(os, f.evidence); os << "}";
    }
    if (!r.findings.empty()) { NL(); I(1); }
    os << "]";
    SEP(first); I(1); os << "\"summary\":{\"violations\":" << r.violations << ",\"warnings\":" << r.warnings
        << ",\"clean\":" << ((r.violations == 0) ? "true" : "false")
        << ",\"exitCode\":" << r.exitCode << "}";
    SEP(first); I(1); os << "\"exitCode\":" << r.exitCode << ",\"error\":" << JsonW(r.fatalError);
    NL(); os << "}"; os << "\n";
}
static void WriteHuman(std::ostream& os, const Report& r) {
    os << kToolName << " " << kToolVersion << "\n";
    if (r.target.found) {
        os << "Target: pid=" << r.target.pid << " " << W2U(r.target.name) << " [" << W2U(r.target.path) << "]\n";
        os << "        version=" << W2U(r.target.fileVersion) << " expected=" << W2U(kExpectedFileVersion)
           << " match=" << (r.target.versionMatch ? "yes" : "NO") << "\n";
    } else if (!r.fatalError.empty()) {
        os << "Target: not found (" << W2U(r.fatalError) << ")\n";
    }
    if (r.byfron.found) {
        os << "Byfron: .byfron " << HexU64(r.byfron.sectionBase) << " size " << HexU64(r.byfron.sectionSize)
           << " type=" << W2U(r.byfron.memoryType) << " private=" << r.byfron.pagesPrivate << "/" << r.byfron.pagesTotal
           << " patches=" << r.byfron.patchesMatched << "/" << r.byfron.patchesTotal
           << " (mismatched " << r.byfron.patchesMismatched << ")\n";
    } else if (!r.byfron.error.empty()) {
        os << "Byfron: " << W2U(r.byfron.error) << "\n";
    }
    int suspMods = 0; for (auto& m : r.modules) if (m.suspicious) suspMods++;
    int suspThreads = 0; for (auto& t : r.threads) if (t.suspicious) suspThreads++;
    os << "Modules: " << r.modules.size() << " loaded, " << suspMods << " suspicious\n";
    os << "Threads: " << r.threadCount << " enumerated, " << suspThreads << " suspicious\n";
    os << "Crashes: " << r.crashes.newDumps.size() << " new dump(s) since process start\n";
    os << "Log: " << (r.playerLog.found ? W2U(r.playerLog.path) : "(no Player log)") << " blockedDll=" << r.playerLog.blockedDllCount
       << " flagged=" << r.playerLog.flaggedBlockedDllCount << " benign=" << r.playerLog.benignBlockedDllCount << "\n";
    for (auto& f : r.findings) {
        os << (f.severity == "violation" ? "[VIOLATION] " : f.severity == "warning" ? "[WARNING] " : "[INFO] ")
           << f.id << ": " << f.title << "\n";
        os << "    " << f.detail << "\n";
        for (auto& e : f.evidence) os << "    - " << e << "\n";
    }
    os << "Summary: " << r.violations << " violation(s), " << r.warnings << " warning(s) -> "
       << (r.violations ? "VIOLATION DETECTED" : (r.exitCode == 2 ? "NO TARGET / ERROR" : "CLEAN")) << "\n";
}

// ----------------------------------------------------------------------------
// Self-test with synthetic violation fixtures
// ----------------------------------------------------------------------------
static bool WriteTextFile(const std::wstring& path, const std::string& content) {
    std::ofstream f(fs::path(path), std::ios::binary);
    if (!f) return false; f.write(content.data(), (std::streamsize)content.size()); return (bool)f;
}
static bool RunSelftest(Report& r, bool simulateViolation, std::wstring& err) {
    r = Report{};
    r.selftest = true; r.simulatedViolation = simulateViolation; r.timestampFt = NowFt();
    std::wstring root = TempDir() + L"violation-reader-selftest-" + std::to_wstring(GetCurrentProcessId());
    std::wstring crashDir = root + L"\\crashes";
    std::wstring logDir = root + L"\\logs";
    std::error_code ec;
    fs::remove_all(fs::path(root), ec);
    fs::create_directories(fs::path(crashDir), ec);
    fs::create_directories(fs::path(logDir), ec);
    std::wstring logPath = logDir + L"\\0.751.0.7511594_selftest_Player_SELFTEST_last.log";
    std::wstring dumpPath = crashDir + L"\\selftest-simulated.dmp";
    uint64_t now = NowFt();
    uint64_t since = now - 600000000ULL; // 60s ago (FILETIME 100ns units)

    if (simulateViolation) {
        WriteTextFile(logPath, "2026-01-01T00:00:00Z Info [FLog::Output] ROBLOX selftest\n"
                               "2026-01-01T00:00:01Z Warning [FLog::Output] Blocked DLL: executor.dll (simulated detection)\n"
                               "2026-01-01T00:00:02Z Info [FLog::Output] Blocked DLL: bewst.me_sim.dll\n");
        std::vector<uint8_t> dummy(64, 0x4D);
        std::ofstream df(fs::path(dumpPath), std::ios::binary);
        if (df) { df.write((const char*)dummy.data(), (std::streamsize)dummy.size()); df.close(); }
    } else {
        WriteTextFile(logPath, "2026-01-01T00:00:00Z Info [FLog::Output] ROBLOX selftest clean\n");
    }

    r.target.found = true; r.target.simulated = true; r.target.pid = GetCurrentProcessId();
    r.target.name = L"RobloxPlayerBeta.exe"; r.target.path = L"C:\\simulated\\Versions\\" + std::wstring(kExpectedVersion) + L"\\RobloxPlayerBeta.exe";
    r.target.versionMatch = true; r.target.pinnedPathMatch = true; r.target.fileVersion = kExpectedFileVersion;
    r.target.startTime = since;

    // Build a synthetic Byfron check (same shape as the live collector).
    r.byfron.found = true;
    r.byfron.moduleName = L"RobloxPlayerBeta.dll";
    r.byfron.modulePath = L"C:\\simulated\\Versions\\" + std::wstring(kExpectedVersion) + L"\\RobloxPlayerBeta.dll";
    r.byfron.moduleBase = 0x7FF900000000ULL;
    r.byfron.sectionBase = 0x7FF900700000ULL;
    r.byfron.sectionSize = 0xF3F000ULL;
    r.byfron.pagesTotal = (int)(r.byfron.sectionSize / 0x1000);
    r.byfron.patchesTotal = (int)(sizeof(Patches) / sizeof(Patches[0]));
    if (simulateViolation) {
        r.byfron.pagesPrivate = r.byfron.pagesTotal; r.byfron.pagesMapped = 0; r.byfron.pagesImage = 0; r.byfron.memoryType = L"MEM_PRIVATE";
        r.byfron.patchesMatched = r.byfron.patchesTotal; r.byfron.patchesMismatched = 0;
        ModuleInfo bad; bad.name = L"executor.dll"; bad.path = L"C:\\Users\\operator\\Documents\\rbx-stuff\\executor\\bin\\executor.dll";
        bad.base = 0x7FFA00000000ULL; bad.size = 0x100000; bad.suspicious = true; bad.reason = L"module name matches executor/injected-module pattern";
        ModuleInfo good; good.name = L"RobloxPlayerBeta.dll"; good.path = r.byfron.modulePath; good.base = r.byfron.moduleBase; good.size = 0x1000000;
        r.modules = { good, bad };
        ThreadInfo th; th.tid = 4242; th.start = 0x7FFA00001234ULL; th.module = L"executor.dll"; th.suspicious = true;
        th.reason = L"thread starts in suspicious module executor.dll"; r.threads = { th };
    } else {
        r.byfron.pagesPrivate = 0; r.byfron.pagesMapped = r.byfron.pagesTotal; r.byfron.pagesImage = 0; r.byfron.memoryType = L"MEM_MAPPED";
        r.byfron.patchesMatched = 0; r.byfron.patchesMismatched = r.byfron.patchesTotal;
        ModuleInfo good; good.name = L"RobloxPlayerBeta.dll"; good.path = r.byfron.modulePath; good.base = r.byfron.moduleBase; good.size = 0x1000000;
        r.modules = { good };
    }
    r.threadCount = (int)r.threads.size();

    AnalyzeCrashDumps(crashDir, since, r.crashes);
    AnalyzePlayerLogFile(logPath, r.playerLog);
    BuildFindings(r);
    r.exitCode = r.violations > 0 ? 1 : 0;
    fs::remove_all(fs::path(root), ec);
    if (simulateViolation) {
        // Ensure all expected violation classes were exercised by the real analyzer.
        bool hasByfron = false, hasModule = false, hasThread = false, hasCrash = false, hasLog = false;
        for (auto& f : r.findings) {
            if (f.id.rfind("byfron_", 0) == 0) hasByfron = true;
            if (f.id == "suspicious_module") hasModule = true;
            if (f.id == "suspicious_thread") hasThread = true;
            if (f.id == "crash_dump_created") hasCrash = true;
            if (f.id == "player_log_blocked_dll") hasLog = true;
        }
        if (!(hasByfron && hasModule && hasThread && hasCrash && hasLog)) {
            err = L"selftest did not produce all simulated violation classes";
            r.exitCode = 2; return false;
        }
    } else if (r.violations != 0) {
        err = L"clean selftest unexpectedly reported violations"; r.exitCode = 2; return false;
    }
    return true;
}

// ----------------------------------------------------------------------------
// CLI
// ----------------------------------------------------------------------------
struct Options {
    std::wstring action = L"check";
    bool json = false;
    bool simulate = false;
    DWORD pid = 0;
    int intervalMs = 500;
    int iterations = 0; // watch: 0 = infinite
    std::wstring crashDir, logFile;
};
static void Usage() {
    printf("bewst.me Violation Reader - Roblox 0.751.0.7511594 (%s)\n", W2U(kExpectedVersion).c_str());
    printf("usage:\n");
    printf("  violation-reader check [--pid <pid>] [--json] [--crash-dir <dir>] [--log-file <file>]\n");
    printf("  violation-reader watch [--pid <pid>] [--interval <ms>] [--iterations <n>] [--json]\n");
    printf("  violation-reader selftest [--simulate-violation] [--json]\n");
    printf("exit codes: 0 clean, 1 violation detected, 2 no target / usage / error\n");
}
static int wmain_impl(int argc, wchar_t** argv) {
    Options o;
    if (argc >= 2) {
        std::wstring a = argv[1];
        if (a == L"check" || a == L"watch" || a == L"selftest") o.action = a;
        else if (a == L"--help" || a == L"-h" || a == L"/?") { Usage(); return 0; }
        else if (a[0] != L'-') { Usage(); return 2; }
    }
    for (int i = 2; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--json") o.json = true;
        else if (a == L"--simulate-violation") o.simulate = true;
        else if (a == L"--pid" && i + 1 < argc) o.pid = (DWORD)_wtoi(argv[++i]);
        else if (a == L"--interval" && i + 1 < argc) o.intervalMs = _wtoi(argv[++i]);
        else if (a == L"--iterations" && i + 1 < argc) o.iterations = _wtoi(argv[++i]);
        else if (a == L"--crash-dir" && i + 1 < argc) o.crashDir = argv[++i];
        else if (a == L"--log-file" && i + 1 < argc) o.logFile = argv[++i];
        else if (a == L"--help" || a == L"-h") { Usage(); return 0; }
        else { fprintf(stderr, "unknown option: %ls\n", a.c_str()); Usage(); return 2; }
    }
    if (o.action == L"selftest") {
        Report r; std::wstring err;
        bool ok = RunSelftest(r, o.simulate, err);
        if (!ok && !err.empty()) r.fatalError = err;
        if (o.json) WriteJson(std::cout, r, false); else WriteHuman(std::cout, r);
        return r.exitCode;
    }
    if (o.action == L"watch") {
        bool anyViolation = false; int iter = 0;
        for (;;) {
            ++iter;
            Report r; std::wstring err;
            bool ok = CollectLive(r, o.pid, o.crashDir, o.logFile, err);
            r.watch = true; r.iteration = iter;
            if (!ok) { if (r.fatalError.empty()) r.fatalError = err; r.exitCode = 2; }
            if (r.violations > 0) anyViolation = true;
            if (o.json) WriteJson(std::cout, r, true); else WriteHuman(std::cout, r);
            std::cout.flush();
            if (!ok) return 2;
            if (o.iterations > 0 && iter >= o.iterations) break;
            Sleep((DWORD)(o.intervalMs > 0 ? o.intervalMs : 500));
        }
        return anyViolation ? 1 : 0;
    }
    // check
    Report r; std::wstring err;
    bool ok = CollectLive(r, o.pid, o.crashDir, o.logFile, err);
    if (!ok && r.fatalError.empty()) r.fatalError = err;
    if (o.json) WriteJson(std::cout, r, false); else WriteHuman(std::cout, r);
    return r.exitCode;
}
int wmain(int argc, wchar_t** argv) {
    // Make stdout UTF-8-friendly for JSON consumers.
    SetConsoleOutputCP(CP_UTF8);
    return wmain_impl(argc, argv);
}


