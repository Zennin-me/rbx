#include "violation_bridge.hpp"
#include "win.hpp"
#include <cstdio>
#include <string>
#include <vector>

namespace {

std::wstring FindViolationReader() {
    std::wstring dir = ExeDir();
    const wchar_t* candidates[] = {
        L"\\violation-reader.exe",
        L"\\..\\..\\violation-reader\\bin\\violation-reader.exe",
        L"\\..\\violation-reader\\bin\\violation-reader.exe",
    };
    for (auto* rel : candidates) {
        std::wstring p = dir + rel;
        if (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) {
            wchar_t full[MAX_PATH];
            if (GetFullPathNameW(p.c_str(), MAX_PATH, full, nullptr)) return full;
            return p;
        }
    }
    return L"";
}

} // namespace

int RunViolationReader(int argc, wchar_t** argv) {
    std::wstring reader = FindViolationReader();
    if (reader.empty()) {
        printf("[-] violation-reader.exe not found (build violation-reader or place it next to rbx-exec.exe)\n");
        return 2;
    }
    std::wstring cmdline = L"\"" + reader + L"\"";
    if (argc <= 2) cmdline += L" check";
    for (int i = 2; i < argc; ++i) {
        cmdline += L" \"";
        cmdline += argv[i];
        cmdline += L"\"";
    }
    std::vector<wchar_t> cl(cmdline.begin(), cmdline.end());
    cl.push_back(0);
    STARTUPINFOW si{ sizeof(si) };
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(reader.c_str(), cl.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) {
        printf("[-] failed to launch violation-reader (error %lu)\n", GetLastError());
        return 2;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD ec = 2;
    GetExitCodeProcess(pi.hProcess, &ec);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (int)ec;
}
