// bewst.me CLI / injector entry point.
// Target profile is selected in dll/roblox/config.hpp.
#include <Windows.h>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>
#include "../dll/roblox/config.hpp"
#include "auth_cli.hpp"
#include "injector.hpp"
#include "ipc.hpp"
#include "violation_bridge.hpp"
#include "win.hpp"

static int PrintUsage() {
    printf("bewst.me Executor CLI (Roblox %ls / %ls)\n"
           "usage:\n"
           "  rbx-exec inject [--pid <pid> | --process <name>] [--place <id>] [--attach]\n"
           "                                                inject into a running process or launch Roblox\n"
           "  rbx-exec attach [--pid <pid> | --process <name>] [--place <id>] inject into a running process (relaunches the pinned build at the same place if the running build is unsupported)\n"
           "  rbx-exec processes [--all]                    list running processes (Roblox first)\n"
           "  rbx-exec status [--pid <pid>]                 show executor status\n"
           "  rbx-exec exec <file|-> [-e <code>] [--place <id>] [--pid <pid>]   execute a script\n"
           "  rbx-exec eval <code|-> [--place <id>] [--pid <pid>]             evaluate code and print the result\n"
           "  rbx-exec queue <file> [--pid <pid>]           queue a script for the next teleport (TP handler)\n"
           "  rbx-exec auth <status|begin|poll|redeem|premium|login|logout>\n"
           "                                                licence gate (begin/poll/redeem are the GUI's JSON API)\n"
           "  rbx-exec violations [check|watch|selftest] [--json] ...         run the violation-reader\n",
           Target::kRobloxVersion, Target::kVersion);
    return 1;
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) return PrintUsage();
    std::wstring cmd = argv[1];
    if (cmd == L"auth") return auth_cli::Run(argc, argv);

    // The gate runs before anything that touches the client, the injected
    // runtime or Roblox itself. Process enumeration and usage stay open.
    const bool unrestricted = cmd == L"processes" || cmd == L"list" ||
        cmd == L"help" || cmd == L"-h" || cmd == L"--help";
    if (!unrestricted && !auth_cli::ensure_authorized()) {
        fprintf(stderr, "[-] licence check failed - run 'rbx-exec auth login'\n");
        return 4;
    }

    if (cmd == L"violations" || cmd == L"violation") return RunViolationReader(argc, argv);

    DWORD reqPid = 0;
    uint64_t place = 0; // 0 = Roblox home (do not force a default experience)
    std::wstring fileOrCode;
    std::wstring processName;
    bool haveCode = false;
    bool attachOnly = false;
    bool listAll = false;
    for (int i = 2; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--pid" && i + 1 < argc) reqPid = (DWORD)_wtoi(argv[++i]);
        else if (a == L"--process" && i + 1 < argc) processName = argv[++i];
        else if (a == L"--place" && i + 1 < argc) place = _wtoi64(argv[++i]);
        else if (a == L"--attach" || a == L"--no-launch") attachOnly = true;
        else if (a == L"--all") listAll = true;
        else if (a == L"-e" && i + 1 < argc) { fileOrCode = argv[++i]; haveCode = true; }
        else if (a[0] != L'-') { if (fileOrCode.empty() && !haveCode) fileOrCode = a; }
    }

    auto readAll = [&](const std::wstring& path, std::string& out) -> bool {
        if (path == L"-") {
            out.assign(std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>());
            return true;
        }
        std::ifstream f(std::filesystem::path(path), std::ios::binary);
        if (!f) return false;
        out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
        return true;
    };

    if (cmd == L"processes" || cmd == L"list") {
        for (const auto& p : ListProcesses(listAll))
            printf("%lu\t%ls\n", p.pid, p.name.c_str());
        return 0;
    }
    if (cmd == L"inject" || cmd == L"attach") {
        bool noLaunch = attachOnly || cmd == L"attach" || reqPid != 0 || !processName.empty();
        if (!auth_cli::consume_launch()) return 4;
        DWORD pid = EnsureExecutor(reqPid, place, !noLaunch, false, processName);
        if (!pid) return 2;
        printf("executor_attached pid=%lu\n", pid);
        return 0;
    }
    if (cmd == L"status") {
        DWORD pid = reqPid ? reqPid : FindPid();
        if (!pid) { printf("no Roblox process\n"); return 2; }
        HANDLE p = ConnectPipe(pid, 1000);
        if (p == INVALID_HANDLE_VALUE) { printf("executor not injected (pid=%lu)\n", pid); return 2; }
        std::string r;
        PipeCmd(p, "STATUS", r);
        CloseHandle(p);
        printf("%s\n", r.c_str());
        return 0;
    }
    if (cmd == L"exec" || cmd == L"eval" || cmd == L"queue") {
        std::string src;
        if (haveCode) {
            int n = WideCharToMultiByte(CP_UTF8, 0, fileOrCode.c_str(), (int)fileOrCode.size(), nullptr, 0, nullptr, nullptr);
            src.resize(n);
            WideCharToMultiByte(CP_UTF8, 0, fileOrCode.c_str(), (int)fileOrCode.size(), src.data(), n, nullptr, nullptr);
        } else {
            if (fileOrCode.empty()) { printf("[-] missing script\n"); return 1; }
            if (!readAll(fileOrCode, src)) { printf("[-] cannot read %ls\n", fileOrCode.c_str()); return 1; }
        }
        if (!auth_cli::consume_launch()) return 4;
        DWORD pid = EnsureExecutor(reqPid, place, true, false, processName);
        if (!pid) return 2;
        HANDLE p = ConnectPipe(pid, 5000);
        if (p == INVALID_HANDLE_VALUE) { printf("[-] cannot connect to executor pipe\n"); return 2; }
        std::string hex, resp;
        HexEncode(src, hex);
        const char* verb = (cmd == L"exec") ? "EXEC_HEX " : (cmd == L"eval") ? "EVAL_HEX " : "QUEUE_HEX ";
        bool ok = PipeCmd(p, std::string(verb) + hex, resp);
        CloseHandle(p);
        if (!ok) { printf("[-] IPC failed\n"); return 2; }
        if (resp.rfind("OK ", 0) == 0) {
            std::string payload;
            HexDecode(resp.substr(3), payload);
            if (cmd == L"eval") printf("%s\n", payload.c_str());
            else printf("[+] %s\n", payload.empty() ? "ok" : payload.c_str());
            return 0;
        }
        if (resp.rfind("ERR ", 0) == 0) {
            std::string payload;
            HexDecode(resp.substr(4), payload);
            printf("[-] error: %s\n", payload.c_str());
            return 3;
        }
        printf("[!] %s\n", resp.c_str());
        return 3;
    }
    return PrintUsage();
}
