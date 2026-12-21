#include "main_thread.hpp"
#include "runtime.hpp"
#include "../logging/logging.hpp"
#include <Windows.h>
#include <atomic>
#include <cstring>
#include <mutex>

namespace {

constexpr UINT kWorkMsg = WM_APP + 0x51;
constexpr UINT_PTR kWorkTimer = 0x51B3;

std::atomic<uint64_t> g_mainHwnd{0};
WNDPROC g_origWndProc = nullptr;
std::mutex g_winMutex;

BOOL CALLBACK FindMainWindowProc(HWND h, LPARAM lp) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId() || !IsWindowVisible(h)) return TRUE;
    char cls[64]{};
    GetClassNameA(h, cls, sizeof(cls));
    if (strcmp(cls, "WINDOWSCLIENT") == 0) {
        *(HWND*)lp = h;
        return FALSE;
    }
    return TRUE;
}

HWND FindMainWindow() {
    HWND h = nullptr;
    EnumWindows(FindMainWindowProc, (LPARAM)&h);
    return h;
}

LRESULT CALLBACK WorkWndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_TIMER && wp == kWorkTimer) {
        RunMainThreadWork();
        return 0;
    }
    if (msg == kWorkMsg) {
        RunMainThreadWork();
        return 0;
    }
    WNDPROC orig = g_origWndProc;
    if (orig) return CallWindowProcW(orig, h, msg, wp, lp);
    return DefWindowProcW(h, msg, wp, lp);
}

} // namespace

void InstallMainThreadWindowHook() {
    std::lock_guard<std::mutex> lk(g_winMutex);
    HWND cur = (HWND)g_mainHwnd.load(std::memory_order_acquire);
    if (cur && IsWindow(cur)) {
        if (GetWindowLongPtrW(cur, GWLP_WNDPROC) != (LONG_PTR)&WorkWndProc) {
            WNDPROC prev = (WNDPROC)SetWindowLongPtrW(cur, GWLP_WNDPROC, (LONG_PTR)&WorkWndProc);
            if (prev) g_origWndProc = prev;
            SetTimer(cur, kWorkTimer, 8, nullptr);
        }
        return;
    }
    HWND h = FindMainWindow();
    if (!h) return;
    WNDPROC prev = (WNDPROC)SetWindowLongPtrW(h, GWLP_WNDPROC, (LONG_PTR)&WorkWndProc);
    if (!prev) {
        logf("main-thread window hook: SetWindowLongPtr failed err=%lu", GetLastError());
        return;
    }
    g_origWndProc = prev;
    g_mainHwnd.store((uint64_t)h, std::memory_order_release);
    SetTimer(h, kWorkTimer, 8, nullptr);
    logf("main-thread window hook installed hwnd=%llX tid=%lu",
         (unsigned long long)(uint64_t)h, GetWindowThreadProcessId(h, nullptr));
}

void NudgeMainThread() {
    HWND h = (HWND)g_mainHwnd.load(std::memory_order_acquire);
    if (h && IsWindow(h)) PostMessageW(h, kWorkMsg, 0, 0);
}
