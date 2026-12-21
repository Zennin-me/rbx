#include "win.hpp"
#include <TlHelp32.h>
#include <algorithm>
#include <filesystem>

static std::wstring NormalizeExeName(std::wstring name) {
    if (name.find(L'.') == std::wstring::npos) name += L".exe";
    return name;
}

DWORD FindPidByName(const std::wstring& name) {
    std::wstring target = NormalizeExeName(name);
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (s == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe{ sizeof(pe) };
    DWORD p = 0;
    if (Process32FirstW(s, &pe)) do {
        if (_wcsicmp(pe.szExeFile, target.c_str()) == 0) { p = pe.th32ProcessID; break; }
    } while (Process32NextW(s, &pe));
    CloseHandle(s);
    return p;
}

DWORD FindPid() {
    return FindPidByName(L"RobloxPlayerBeta.exe");
}

bool ProcessAlive(DWORD pid) {
    if (!pid) return false;
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!h) return false;
    DWORD wait = WaitForSingleObject(h, 0);
    CloseHandle(h);
    return wait == WAIT_TIMEOUT;
}

std::vector<ProcessInfo> ListProcesses(bool all) {
    std::vector<ProcessInfo> out;
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (s == INVALID_HANDLE_VALUE) return out;
    PROCESSENTRY32W pe{ sizeof(pe) };
    if (Process32FirstW(s, &pe)) do {
        if (!pe.th32ProcessID) continue;
        std::wstring name = pe.szExeFile;
        bool roblox = _wcsicmp(name.c_str(), L"RobloxPlayerBeta.exe") == 0 ||
                      name.find(L"Roblox") != std::wstring::npos;
        if (!all && !roblox) continue;
        out.push_back({ pe.th32ProcessID, name });
    } while (Process32NextW(s, &pe));
    CloseHandle(s);
    std::sort(out.begin(), out.end(), [](const ProcessInfo& a, const ProcessInfo& b) {
        bool ar = _wcsicmp(a.name.c_str(), L"RobloxPlayerBeta.exe") == 0;
        bool br = _wcsicmp(b.name.c_str(), L"RobloxPlayerBeta.exe") == 0;
        if (ar != br) return ar > br;
        int c = _wcsicmp(a.name.c_str(), b.name.c_str());
        if (c != 0) return c < 0;
        return a.pid < b.pid;
    });
    return out;
}

uint64_t ModBase(DWORD pid, const wchar_t* name, DWORD* sizeOut) {
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    MODULEENTRY32W me{ sizeof(me) };
    uint64_t base = 0;
    if (Module32FirstW(s, &me)) do {
        if (_wcsicmp(me.szModule, name) == 0) {
            base = (uint64_t)me.modBaseAddr;
            if (sizeOut) *sizeOut = me.modBaseSize;
            break;
        }
    } while (Module32NextW(s, &me));
    CloseHandle(s);
    return base;
}

ULONGLONG ProcessCreateTime(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return 0;
    FILETIME c, e, k, u;
    ULONGLONG t = 0;
    if (GetProcessTimes(h, &c, &e, &k, &u)) {
        ULARGE_INTEGER uu;
        uu.LowPart = c.dwLowDateTime;
        uu.HighPart = c.dwHighDateTime;
        t = uu.QuadPart;
    }
    CloseHandle(h);
    return t;
}

std::wstring BaseName(const wchar_t* p) {
    std::wstring s = p;
    size_t i = s.find_last_of(L"\\/");
    return i == std::wstring::npos ? s : s.substr(i + 1);
}

std::wstring ExeDir() {
    wchar_t buf[MAX_PATH];
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return std::filesystem::path(buf).parent_path().wstring();
}

uint64_t AlignUp(uint64_t v, uint64_t a) {
    return (v + a - 1) & ~(a - 1);
}
