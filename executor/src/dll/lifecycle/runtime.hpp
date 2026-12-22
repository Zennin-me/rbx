#pragma once
#include <Windows.h>

DWORD WINAPI PumpThread(LPVOID);
DWORD WINAPI IpcThread(LPVOID);
void NotifyMainThreadWork();
