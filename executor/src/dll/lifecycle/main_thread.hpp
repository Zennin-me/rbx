#pragma once
#include <cstdint>

// Subclasses Roblox's main window (WINDOWSCLIENT) and installs a lightweight
// WM_TIMER on the window's thread (the game's main thread). Each tick calls
// RunMainThreadWork() so executor Lua never runs concurrently with engine Lua.
void InstallMainThreadWindowHook();

// Posts a custom message to the main window so pending work runs immediately.
void NudgeMainThread();

// Implemented in runtime.cpp: drains pending init / post-attach / IPC jobs.
void RunMainThreadWork();
