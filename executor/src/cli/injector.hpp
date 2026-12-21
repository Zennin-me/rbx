#pragma once
#include <Windows.h>
#include <cstdint>
#include <string>

bool RemapAndPatch(DWORD pid, HANDLE process, bool quiet = false);
bool PoolPartyInject(DWORD pid, HANDLE process, const std::wstring& dllPath, bool quiet = false);
DWORD EnsureExecutor(DWORD requestedPid = 0, uint64_t placeId = 0, bool allowRelaunch = true,
                     bool quiet = false, const std::wstring& processName = L"");
