#pragma once
#include <Windows.h>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include <mutex>
#include "../roblox/config.hpp"

// Raw Luau TValue layout used by the executor.
struct TValue {
    uint64_t val;
    uint32_t extra;
    int32_t tt;
};

enum : int {
    TT_NIL = 0,
    TT_BOOL = 1,
    TT_LIGHTUD = 2,
    TT_NUMBER = 3,
    TT_VECTOR = 4,
    TT_STRING = 5,
    TT_TABLE = 6,
    TT_FUNCTION = 7,
    TT_USERDATA = 8,
    TT_THREAD = 9,
    TT_BUFFER = 10
};

inline uint64_t rd64(uint64_t a) { return *(volatile uint64_t*)a; }
inline uint32_t rd32(uint64_t a) { return *(volatile uint32_t*)a; }
inline uint16_t rd16(uint64_t a) { return *(volatile uint16_t*)a; }
inline uint8_t  rd8(uint64_t a)  { return *(volatile uint8_t*)a; }
inline void wr64(uint64_t a, uint64_t v) { *(volatile uint64_t*)a = v; }
inline void wr32(uint64_t a, uint32_t v) { *(volatile uint32_t*)a = v; }
inline void wr8(uint64_t a, uint8_t v)   { *(volatile uint8_t*)a = v; }

uint64_t SafeRd64(uint64_t a);

inline TValue tvFromRaw(uint64_t v) { TValue t; t.val = v; t.extra = 0; t.tt = TT_NIL; return t; }
inline TValue tvNil() { TValue t{}; t.tt = TT_NIL; return t; }
inline TValue tvBool(bool b) { TValue t{}; t.val = b ? 1 : 0; t.tt = TT_BOOL; return t; }
inline TValue tvNum(double d) { TValue t{}; memcpy(&t.val, &d, 8); t.tt = TT_NUMBER; return t; }
inline TValue tvLightUD(void* p) { TValue t{}; t.val = (uint64_t)p; t.tt = TT_LIGHTUD; return t; }
inline TValue tvObj(uint64_t p, int tt) { TValue t{}; t.val = p; t.tt = tt; return t; }

struct LuaApi {
    void* L = nullptr;
    uint64_t gt = 0;
    uint64_t env = 0;      // executor environment table (LuaTable*)
    uint64_t runtimeEnv = 0; // clean FlowAuth/Luraph-compatible runtime environment
    uint64_t helpers = 0;  // table of precompiled helper closures
    uint64_t sc = 0;
    uint64_t dm = 0;
    bool ready = false;
    uint32_t generation = 0;
};

extern LuaApi g_lua;
extern std::mutex g_luaMutex;       // serializes Lua usage between pump thread and IPC jobs
extern thread_local uint64_t g_cCallL; // lua_State* of the thread currently inside an executor C closure
extern thread_local uint64_t g_cArgTop; // L->top captured at entry to the current C closure
extern uint64_t g_exe;              // RobloxPlayerBeta.exe module base
extern volatile LONG g_stage;       // runtime phase for diagnostics

inline uint64_t CurL() { return g_cCallL ? g_cCallL : (uint64_t)g_lua.L; }
inline uint64_t LT() { return (uint64_t)g_lua.L; }
inline uint64_t LTop() { return rd64(CurL() + R::L_Top); }
inline uint64_t LBase() { return rd64(CurL() + R::L_Base); }
inline uint64_t LCi() { return rd64(CurL() + R::L_Ci); }
inline size_t TopOff() { return (size_t)(LTop() - rd64(CurL() + R::L_Stack)); }
inline void SetTop(uint64_t t) { wr64(CurL() + R::L_Top, t); }
inline void RestoreTopOff(size_t off) { SetTop(rd64(CurL() + R::L_Stack) + off); }
inline void PushTV(const TValue& tv) { uint64_t t = LTop(); *(TValue*)t = tv; SetTop(t + 16); }
inline int NArgs() {
    uint64_t top = g_cArgTop ? g_cArgTop : LTop();
    uint64_t base = LBase();
    return top >= base ? (int)((top - base) / 16) : 0;
}
inline TValue* Arg(int i) {
    if (i < 1) return nullptr;
    uint64_t base = LBase();
    uint64_t top = g_cArgTop ? g_cArgTop : LTop();
    if (base + (uint64_t)i * 16 > top) return nullptr;
    return (TValue*)(base + (uint64_t)(i - 1) * 16);
}
inline TValue* ArgNeg(int i) { return (TValue*)(LTop() - (uint64_t)(-i) * 16); }

typedef int  (__fastcall *LuaVMLoad_t)(void* L, void* blob, const char* chunkname, int env);
typedef int  (__fastcall *LuaResume_t)(void* L, void* from, int nargs);
typedef void (__fastcall *LuaDCallInt_t)(void* L, void* funcSlot, int nresults, int preparereentry);
typedef void (__fastcall *LuaPushLStr_t)(void* L, const char* s, size_t len);
typedef uint64_t (__fastcall *LuaHNew_t)(void* L, int narray, int nhash);
typedef void (__fastcall *LuaSetTop_t)(void* L, int idx);

int RawLoad(void* L, void* blob, const char* name, int env);
int RawResume(void* L, int nargs);
// Rewrites userdata-accelerated opcodes (NAMECALLUDATA/GETUDATAKS/SETUDATAKS)
// back to generic equivalents in a freshly loaded chunk so metatable
// __index/__namecall hooks observe real Instance accesses.
void RewriteLoadedChunkOpcodes(TValue closure);
// Ensure at least `slots` free TValue slots above L->top (grows the Lua stack).
bool EnsureLuaStack(uint64_t L, int slots);
std::string ReadTString(uint64_t ts);
bool TVToString(const TValue& tv, std::string& out);
std::string TVString(const TValue& tv);
void PushString(const std::string& s);
TValue MakeString(const std::string& s);
int RaiseLuaError(const char* msg); // raises via luaL_error; only if it unexpectedly fails
uint64_t CallerLuaEnvAtLevel(int level); // environment table of the level-th Lua caller (1 = immediate Lua caller; <=0 = executor environment)
bool SetCallerLuaEnvAtLevel(int level, uint64_t env); // set environment of the level-th Lua closure (setfenv numeric form)
bool IsActiveLuaState(uint64_t L); // true when L belongs to the active ScriptContext Lua state (shares global_State)
// Gates executor C-closure/metamethod dispatch during ScriptContext swaps so an
// in-flight call from the previous Lua state can never observe the new state's
// globals or cleared pointers.
struct ApiCallGuard {
    bool ok = false;
    bool counted = false;
    explicit ApiCallGuard(uint64_t L);
    ~ApiCallGuard();
};
struct ApiMutationGuard {
    ApiMutationGuard();
    ~ApiMutationGuard();
};
uint64_t CallerLuaEnv(); // environment table of the nearest Lua caller frame
bool RunSync(const std::string& source, const char* chunkname, uint64_t envTable,
             const std::vector<TValue>& args, std::vector<TValue>& results, std::string& err);

// Elevates a lua_State thread to full executor capabilities (thread ExtraSpace at
// L+0x10, identity +0x58, capabilities +0x80) and sets the null-Proto default mask.
void ElevateThreadCaps(uint64_t L, bool setIdentity);

inline std::string ArgStr(int i) { TValue* a = Arg(i); return a ? TVString(*a) : std::string(); }
inline bool ArgIsNil(int i) { TValue* a = Arg(i); return !a || a->tt == TT_NIL; }
