#include "ipc.hpp"
#include <cstdio>

bool HexEncode(const std::string& in, std::string& out) {
    static const char* h = "0123456789abcdef";
    out.clear();
    out.reserve(in.size() * 2);
    for (unsigned char c : in) { out += h[c >> 4]; out += h[c & 15]; }
    return true;
}

bool HexDecode(const std::string& h, std::string& out) {
    out.clear();
    if (h.size() % 2) return false;
    out.reserve(h.size() / 2);
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i + 1 < h.size(); i += 2) {
        int a = nib(h[i]), b = nib(h[i + 1]);
        if (a < 0 || b < 0) return false;
        out += (char)((a << 4) | b);
    }
    return true;
}

HANDLE ConnectPipe(DWORD pid, int timeoutMs) {
    wchar_t name[128];
    swprintf(name, L"\\\\.\\pipe\\northstar_%lu", pid);
    ULONGLONG t0 = GetTickCount64();
    for (;;) {
        HANDLE h = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE) return h;
        if (GetTickCount64() - t0 > (ULONGLONG)timeoutMs) return INVALID_HANDLE_VALUE;
        Sleep(100);
    }
}

bool PipeCmd(HANDLE pipe, const std::string& line, std::string& resp) {
    std::string out = line + "\n";
    DWORD wr = 0;
    if (!WriteFile(pipe, out.data(), (DWORD)out.size(), &wr, nullptr)) return false;
    FlushFileBuffers(pipe);
    resp.clear();
    char c;
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(pipe, &c, 1, &got, nullptr) || got == 0) return false;
        if (c == '\n') break;
        resp += c;
        if (resp.size() > (4 << 20)) break;
    }
    if (!resp.empty() && resp.back() == '\r') resp.pop_back();
    return true;
}

bool PipeAlive(DWORD pid, std::string* pong) {
    HANDLE p = ConnectPipe(pid, 200);
    if (p == INVALID_HANDLE_VALUE) return false;
    std::string r;
    bool ok = PipeCmd(p, "PING", r);
    CloseHandle(p);
    if (pong) *pong = r;
    return ok && r.rfind("PONG", 0) == 0;
}

bool WaitForPipeAndReady(DWORD pid, int timeoutMs) {
    ULONGLONG t0 = GetTickCount64();
    while (GetTickCount64() - t0 < (ULONGLONG)timeoutMs) {
        std::string pong;
        if (PipeAlive(pid, &pong) && pong.find("ready") != std::string::npos) return true;
        Sleep(200);
    }
    return false;
}
