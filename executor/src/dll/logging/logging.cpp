#include "logging.hpp"
#include "../filesystem/filesystem.hpp"
#include <cstdarg>
#include <filesystem>

FILE* g_log = nullptr;
CRITICAL_SECTION g_logCs;

void LogInit() {
    std::filesystem::path logDir = LogsDir();
    std::error_code ec;
    std::filesystem::create_directories(logDir, ec);
    std::filesystem::path logPath = LogFilePath();
    g_log = _wfopen(logPath.c_str(), L"w");
    if (!g_log) {
        wchar_t tmp[MAX_PATH]{};
        GetTempPathW(MAX_PATH, tmp);
        wchar_t fallback[MAX_PATH]{};
        wcscat_s(fallback, tmp);
        wcscat_s(fallback, L"bewst-executor.log");
        g_log = _wfopen(fallback, L"w");
    }
}

void logf(const char* fmt, ...) {
    if (!g_log) return;
    EnterCriticalSection(&g_logCs);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fputc('\n', g_log);
    fflush(g_log);
    LeaveCriticalSection(&g_logCs);
}
