#pragma once
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
#include "lua.hpp"

extern std::unordered_map<std::string, uint64_t> g_helpers; // name -> rooted helper closure
extern std::recursive_mutex g_helpersMutex;
uint64_t FindHelper(const std::string& name);

// Calls a Lua closure from inside a C function and returns its results.
// Stack-reallocation safe: all pointers are recomputed from L->stack after the call.
bool CallClosure(uint64_t closure, const std::vector<TValue>& args, int nresultsWanted,
                 std::vector<TValue>& results, int* outStatus = nullptr, bool propagateError = false);
bool CallHelper(const std::string& name, const std::vector<TValue>& args, std::vector<TValue>& results);
