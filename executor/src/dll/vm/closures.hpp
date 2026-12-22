#pragma once
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <vector>
#include "lua.hpp"

typedef int (__fastcall *LuaCFn)(void* L);

extern std::vector<uint64_t> g_closurePool;
extern std::vector<uint64_t> g_luaClosurePool;
extern std::mutex g_closurePoolMutex;
extern std::recursive_mutex g_closureMapMutex; // guards wrap/hook/debug maps across context swaps
extern uint64_t g_root; // persistent Lua table holding all C++-owned Lua values
extern std::unordered_map<uint64_t, LuaCFn> g_closureFns;
extern std::mutex g_closureFnMutex;
extern std::unordered_map<uint64_t, uint64_t> g_wrapTargets; // legacy alias (kept for compatibility)

struct WrapState {
    uint64_t target = 0;
};
extern std::unordered_map<uint64_t, WrapState> g_wrapStates; // yieldable wrapper C closure -> state
struct NativeHookState {
    uint64_t origCFn = 0;
    uint64_t origContRaw = 0;
    uint64_t origDebugName = 0;
    uint64_t backupClosure = 0;
    uint64_t backupWrapper = 0;
    uint64_t currentHook = 0;
    uint8_t origNups = 0;
};
extern std::unordered_map<uint64_t, NativeHookState> g_nativeHooks; // hooked native C closure -> original state
extern std::unordered_map<uint64_t, uint64_t> g_nativeHookFrames; // raw native backup closure -> hooked target
extern std::unordered_map<uint64_t, uint64_t> g_closureDebugRef; // closure -> closure whose debug info to report
extern std::unordered_map<uint64_t, uint64_t> g_hookOriginal; // hooked closure -> original behavior backup
extern uint64_t g_dispatchProto; // Proto of function(...) return __NS_TARGET(...) end

bool RootClosures(const std::vector<uint64_t>& closures);
bool RootLuaValue(const TValue& value);
bool HarvestClosures(size_t count);
bool ReplenishClosures(size_t count);
uint64_t TakeClosure(LuaCFn fn);
TValue MakeCFn(LuaCFn fn);
int __fastcall WrapDispatch(void* Lv);
int __fastcall WrapContinuation(void* Lv, int status);
int __fastcall NativeHookBody(void* Lv);
uint64_t RawCloneCClosure(uint64_t target);
uint64_t GetCClosureTrampoline();

uint64_t MakeWrapperClosure(uint64_t target);
uint64_t CloneLuaClosureObject(uint64_t target);
uint64_t NewBlankClosure();
bool RootFreshClosure(uint64_t cl);
uint64_t CloneClosureBehavior(uint64_t target);
bool IsWrapperClosure(uint64_t cl);
uint64_t GetClosureDebugRef(uint64_t cl);
bool GetCClosureNameLookup(uint64_t cl, std::string& out);
uint64_t GetClosureDebugOverrideChecked(uint64_t f);
// Raw backup closure of a hooked native C closure -> the hooked target closure.
// Debug stack inspection reports the target's identity for frames executing the
// original body so callers cannot observe the hook through closure addresses.
uint64_t GetNativeHookFrameOrigin(uint64_t cl);

// Clear per-environment runtime state when a new ScriptContext/Lua state is built
// (for example after a teleport). Prevents stale pointers across generations.
void ResetClosureState();
void ResetCoreApiState();
void ResetDebugApiState();
void ResetInstanceApiState();
