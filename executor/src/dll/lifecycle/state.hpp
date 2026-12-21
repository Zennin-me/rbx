#pragma once
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
#include "../vm/lua.hpp"

// Shared mutable executor state (guarded by g_stateMutex where needed).
extern std::vector<std::string> g_teleportQueue;
extern std::unordered_map<uint64_t, int> g_threadIdentity; // lua_State* -> identity (default 8)
extern std::vector<uint64_t> g_ourClosures;                // executor-created C closures
extern std::mutex g_stateMutex;
extern uint64_t g_startTick;
extern volatile int g_fpsCap;
extern std::string g_consoleTitle;
extern int g_execCount;
