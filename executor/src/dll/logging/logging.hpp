#pragma once
#include <Windows.h>
#include <cstdio>

extern FILE* g_log;
extern CRITICAL_SECTION g_logCs;

void LogInit();
void logf(const char* fmt, ...);
