#pragma once
#include <Windows.h>
#include <cstdint>
#include <string>
#include <vector>

struct ProcessInfo {
    DWORD pid;
    std::wstring name;
};

DWORD FindPid();
DWORD FindPidByName(const std::wstring& name);
bool ProcessAlive(DWORD pid);
std::vector<ProcessInfo> ListProcesses(bool all = false);
uint64_t ModBase(DWORD pid, const wchar_t* name, DWORD* sizeOut = nullptr);
ULONGLONG ProcessCreateTime(DWORD pid);
std::wstring BaseName(const wchar_t* path);
std::wstring ExeDir();
uint64_t AlignUp(uint64_t value, uint64_t alignment);
