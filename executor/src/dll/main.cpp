// bewst.me Executor - injected core DLL entry point.
// Target profile is selected in roblox/config.hpp.
#define NOMINMAX
#include <Windows.h>
#include <filesystem>
#include "filesystem/filesystem.hpp"
#include "logging/logging.hpp"
#include "vm/lua.hpp"
#include "bytecode/signer.hpp"
#include "lifecycle/runtime.hpp"
#include "lifecycle/state.hpp"

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "winhttp.lib")

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        InitializeCriticalSection(&g_logCs);
        EnsureRuntimeLayout();
        LogInit();
        g_exe = (uint64_t)GetModuleHandleA(nullptr);
        g_startTick = GetTickCount64();
        logf("bewst.me executor DLL loaded pid=%lu exe=%llX", GetCurrentProcessId(), (unsigned long long)g_exe);

        g_signer.Init(g_exe);
        bool signerReady = g_signer.Prepare();
        logf("bytecode signer ready=%d layers=%zu", signerReady ? 1 : 0, g_signer.LayerCount());

        EnsureRuntimeLayout();
        HANDLE t1 = CreateThread(nullptr, 0, PumpThread, nullptr, 0, nullptr);
        if (t1) CloseHandle(t1);
        HANDLE t2 = CreateThread(nullptr, 0, IpcThread, nullptr, 0, nullptr);
        if (t2) CloseHandle(t2);
    }
    return TRUE;
}

