#include "../vm/api.hpp"
#include "../vm/call_helpers.hpp"
#include "../bytecode/compiler.hpp"
#include "../crypto/crypto.hpp"
#include "../roblox/roblox.hpp"
#include "../roblox/reflection.hpp"
#include "../lifecycle/state.hpp"
#include "../logging/logging.hpp"
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace RBXVM;

static std::unordered_map<uint64_t, std::string> g_cclosureNames;

static bool SafeMemcpyTo(void* dst, uint64_t src, size_t n) {
    __try { memcpy(dst, (const void*)src, n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

static int ScanGcRaw(uint64_t L, bool includeTables, TValue* out, int cap) {
    int count = 0;
    __try {
        uint64_t ci = rd64(L + R::L_Ci);
        uint64_t baseci = rd64(L + R::L_BaseCi);
        if (!(ci > baseci && baseci > 0x10000)) return 0;
        for (uint64_t f = baseci; f <= ci; f += R::Ci_Size) {
            uint64_t fslot = rd64(f + R::Ci_Func);
            if (fslot >= 0x10000) {
                TValue fv = *(TValue*)fslot;
                bool luaFrame = fv.tt == TT_FUNCTION && fv.val > 0x10000 && rd8(fv.val + Closure::IsC) == 0;
                if (luaFrame) {
                    uint64_t base = rd64(f);
                    uint64_t top = rd64(f + 0x10);
                    if (base > 0x10000 && top >= base) {
                        uint64_t nslots = (top - base) / 16;
                        if (nslots > 2048) nslots = 2048;
                        for (uint64_t i = 0; i < nslots && count < cap; ++i) {
                            TValue tv = *(TValue*)(base + i * 16);
                            bool want = (tv.tt == TT_FUNCTION && tv.val > 0x10000) ||
                                        (includeTables && tv.tt == TT_TABLE && tv.val > 0x10000);
                            if (!want) continue;
                            bool dup = false;
                            for (int j = 0; j < count; ++j) {
                                if (out[j].tt == tv.tt && out[j].val == tv.val) { dup = true; break; }
                            }
                            if (!dup) out[count++] = tv;
                        }
                    }
                }
            }
            if (f == ci) break;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return count;
}

int __fastcall fn_identifyexecutor(void*) {
    PushString("bewst.me");
    PushString("1.0.0");
    return 2;
}

int __fastcall fn_getgenv(void*) {
    if (g_lua.env < 0x10000) LRET(tvNil());
    LRET(tvObj(g_lua.env, TT_TABLE));
}
int __fastcall fn_getrenv(void*) {
    if (g_lua.gt < 0x10000) LRET(tvNil());
    LRET(tvObj(g_lua.gt, TT_TABLE));
}

// getfenv/setfenv overrides with native Luau stack-level semantics.
static uint64_t CoreFrameAtLevel(uint64_t L, int level) {
    if (level < 0) return 0;
    uint64_t ci = rd64(L + R::L_Ci);
    uint64_t base = rd64(L + R::L_BaseCi);
    if (!ci || !base || ci < base) return 0;
    uint64_t cur = ci;
    for (int i = 0; i < level; ++i) {
        if (cur <= base) return 0;
        cur -= R::Ci_Size;
    }
    return cur;
}

static bool CoreFrameFunc(uint64_t frame, TValue& out) {
    if (!frame || frame < 0x10000) return false;
    uint64_t fslot = rd64(frame + R::Ci_Func);
    if (fslot < 0x10000) return false;
    TValue fv = *(TValue*)fslot;
    if (fv.tt != TT_FUNCTION || fv.val < 0x10000) return false;
    out = fv;
    return true;
}

static const char* CoreTypeName(const TValue* a) {
    if (!a) return "no value";
    switch (a->tt) {
        case TT_NIL: return "nil";
        case TT_BOOL: return "boolean";
        case TT_NUMBER: return "number";
        case TT_STRING: return "string";
        case TT_TABLE: return "table";
        case TT_FUNCTION: return "function";
        case TT_USERDATA: return "userdata";
        case TT_THREAD: return "thread";
        case TT_BUFFER: return "buffer";
        case TT_LIGHTUD: return "userdata";
        default: return "value";
    }
}

static bool ParseEnvLevel(const TValue* a, int& levelOut) {
    double d = 0;
    if (a->tt == TT_NUMBER) {
        memcpy(&d, &a->val, 8);
    } else if (a->tt == TT_STRING) {
        std::string s = ReadTString(a->val);
        const char* start = s.c_str();
        char* end = nullptr;
        d = std::strtod(start, &end);
        if (end == start) return false;
        while (*end && std::isspace((unsigned char)*end)) ++end;
        if (*end != '\0') return false;
    } else {
        return false;
    }
    int level;
    if (d != d || d >= 2147483648.0 || d < -2147483648.0) level = INT32_MIN;
    else level = (int)d;
    levelOut = level;
    return true;
}

int __fastcall fn_getfenv(void*) {
    TValue* a = Arg(1);
    if (!a || a->tt == TT_NIL) {
        // Default is level 1 (the calling function).
        TValue fv{};
        if (CoreFrameFunc(CoreFrameAtLevel(CurL(), 1), fv)) {
            uint64_t env = rd64(fv.val + R::Closure_Env);
            if (env > 0x10000) LRET(tvObj(env, TT_TABLE));
        }
        LRET(tvObj(CallerLuaEnv(), TT_TABLE));
    }
    if (a->tt == TT_FUNCTION) {
        uint64_t cl = a->val;
        if (cl >= 0x10000) {
            uint64_t env = rd64(cl + R::Closure_Env);
            bool isC = rd8(cl + R::Closure_IsC) != 0;
            if (isC) {
                // Roblox's native C closures live in the real globals table;
                // executor C closures expose the calling script environment.
                if (g_lua.gt > 0x10000 && env == g_lua.gt) LRET(tvObj(g_lua.gt, TT_TABLE));
                LRET(tvObj(CallerLuaEnv(), TT_TABLE));
            }
            LRET(tvObj(env > 0x10000 ? env : g_lua.env, TT_TABLE));
        }
        LRET(tvObj(CallerLuaEnv(), TT_TABLE));
    }
    if (a->tt == TT_NUMBER || a->tt == TT_STRING) {
        int level = 0;
        if (!ParseEnvLevel(a, level)) {
            std::string msg = std::string("invalid argument #1 to 'getfenv' (number expected, got ") +
                              CoreTypeName(a) + ")";
            return RaiseLuaError(msg.c_str());
        }
        if (level < 0) return RaiseLuaError("invalid argument #1 to 'getfenv' (level must be non-negative)");
        // getfenv(0) is used by compatibility suites as a global lookup root
        // exposing the executor API; return the calling script environment.
        if (level == 0) LRET(tvObj(CallerLuaEnv(), TT_TABLE));
        TValue fv{};
        if (!CoreFrameFunc(CoreFrameAtLevel(CurL(), level), fv))
            return RaiseLuaError("invalid argument #1 to 'getfenv' (invalid level)");
        uint64_t env = rd64(fv.val + R::Closure_Env);
        if (env > 0x10000) LRET(tvObj(env, TT_TABLE));
        LRET(tvObj(g_lua.env, TT_TABLE));
    }
    {
        std::string msg = std::string("invalid argument #1 to 'getfenv' (number expected, got ") +
                          CoreTypeName(a) + ")";
        return RaiseLuaError(msg.c_str());
    }
}

int __fastcall fn_setfenv(void*) {
    TValue* f = Arg(1);
    TValue* t = Arg(2);
    if (!t || t->tt != TT_TABLE) {
        std::string msg = std::string("invalid argument #2 to 'setfenv' (table expected, got ") +
                          CoreTypeName(t) + ")";
        return RaiseLuaError(msg.c_str());
    }
    if (f && f->tt == TT_FUNCTION) {
        if (f->val < 0x10000 || rd8(f->val + R::Closure_IsC) != 0)
            return RaiseLuaError("'setfenv' cannot change environment of given object");
        wr64(f->val + R::Closure_Env, t->val);
        LRET(*f);
    }
    int level = 1;
    if (!f) return RaiseLuaError("invalid argument #1 to 'setfenv' (number expected, got no value)");
    if (f->tt == TT_NUMBER || f->tt == TT_STRING) {
        if (!ParseEnvLevel(f, level)) {
            std::string msg = std::string("invalid argument #1 to 'setfenv' (number expected, got ") +
                              CoreTypeName(f) + ")";
            return RaiseLuaError(msg.c_str());
        }
    } else {
        std::string msg = std::string("invalid argument #1 to 'setfenv' (number expected, got ") +
                          CoreTypeName(f) + ")";
        return RaiseLuaError(msg.c_str());
    }
    if (level < 0) return RaiseLuaError("invalid argument #1 to 'setfenv' (level must be non-negative)");
    if (level == 0) {
        // Native setfenv(0, t) targets the running thread's global table.
        return 0;
    }
    uint64_t frame = CoreFrameAtLevel(CurL(), level);
    if (!frame) return RaiseLuaError("invalid argument #1 to 'setfenv' (invalid level)");
    TValue fv{};
    if (!CoreFrameFunc(frame, fv) || rd8(fv.val + R::Closure_IsC) != 0)
        return RaiseLuaError("'setfenv' cannot change environment of given object");
    wr64(fv.val + R::Closure_Env, t->val);
    LRET(fv);
}

int __fastcall fn_checkcaller(void*) {
    LRET(tvBool(true));
}
int __fastcall fn_nil(void*) { LRET(tvNil()); }
int __fastcall fn_noop(void*) { return 0; }

int __fastcall fn_iscclosure(void*) {
    TValue* a = Arg(1);
    if (!a || a->tt != TT_FUNCTION) return 0;
    LRET(tvBool(rd8(a->val + R::Closure_IsC) != 0));
}

int __fastcall fn_islclosure(void*) {
    TValue* a = Arg(1);
    if (!a || a->tt != TT_FUNCTION) return 0;
    LRET(tvBool(rd8(a->val + R::Closure_IsC) == 0));
}

int __fastcall fn_isexecutorclosure(void*) {
    TValue* a = Arg(1);
    if (!a || a->tt != TT_FUNCTION || a->val < 0x10000) LRET(tvBool(false));
    uint64_t cl = a->val;
    if (rd8(cl + R::Closure_IsC) != 0) {
        bool ours = std::find(g_ourClosures.begin(), g_ourClosures.end(), cl) != g_ourClosures.end();
        LRET(tvBool(ours));
    }
    uint64_t env = rd64(cl + R::Closure_Env);
    if (env == g_lua.env) LRET(tvBool(true));
    std::vector<TValue> rr;
    bool isExec = false;
    if (env > 0x10000 && CallHelper("is_executor_env", { tvObj(env, TT_TABLE), tvObj(g_lua.env, TT_TABLE) }, rr) && !rr.empty())
        isExec = rr[0].tt == TT_BOOL && (uint32_t)rr[0].val != 0;
    LRET(tvBool(isExec));
}

static std::unordered_set<uint64_t> g_hookProtos;

// Each active hook gets a private clone of the dispatch Proto with the target
// closure patched into its constant slot. This keeps the hooked closure's env
// and upvalue count untouched, so Luau's DUPCLOSURE sharing (zero-upvalue
// closures) stays valid and future closures from the same literal still work.
static uint64_t CallCloneProto(uint64_t src) {
    typedef uint64_t(__fastcall* CloneProto_t)(void*, uint64_t);
    uint64_t proto = 0;
    __try { proto = ((CloneProto_t)(g_exe + R::LuaCloneProto))((void*)CurL(), src); }
    __except (EXCEPTION_EXECUTE_HANDLER) { proto = 0; }
    return proto;
}

static uint64_t MakeHookDispatchProto(uint64_t targetFn) {
    if (!g_dispatchProto) return 0;
    uint64_t anchor = NewBlankClosure();
    if (!anchor) return 0;
    // Keep the fresh anchor on the Lua stack while cloning the Proto (which
    // allocates); otherwise a GC step could collect it before we root it.
    if (!EnsureLuaStack(CurL(), 4)) return 0;
    size_t mark = TopOff();
    PushTV(tvObj(anchor, TT_FUNCTION));
    uint64_t proto = CallCloneProto(g_dispatchProto);
    if (proto < 0x10000) { RestoreTopOff(mark); return 0; }
    uint64_t k = ProtoConsts(proto);
    int sizek = ProtoSizeK(proto);
    if (k < 0x10000 || sizek <= 0 || sizek > 4096) { RestoreTopOff(mark); return 0; }
    bool patched = false;
    for (int i = 0; i < sizek; ++i) {
        TValue* tv = (TValue*)(k + (uint64_t)i * 16);
        if (tv->tt == TT_STRING && tv->val > 0x10000 &&
            ReadTString(tv->val) == "__NS_HOOK_TARGET_SLOT__") {
            tv->val = targetFn;
            tv->extra = 0;
            tv->tt = TT_FUNCTION;
            patched = true;
            break;
        }
    }
    if (!patched) { RestoreTopOff(mark); return 0; }
    wr64(anchor + R::Closure_Proto, proto);
    wr8(anchor + 0x06, 0);
    bool rooted = RootFreshClosure(anchor);
    RestoreTopOff(mark);
    if (!rooted) return 0;
    std::lock_guard<std::recursive_mutex> mapLock(g_closureMapMutex);
    g_hookProtos.insert(proto);
    return proto;
}

int __fastcall fn_newcclosure(void*) {
    TValue* a = Arg(1);
    if (!a || a->tt != TT_FUNCTION) return RaiseLuaError("newcclosure expects a function");
    uint64_t cl = MakeWrapperClosure(a->val);
    if (!cl) return RaiseLuaError("closure pool exhausted");
    {
        std::lock_guard<std::mutex> lk(g_stateMutex);
        g_ourClosures.push_back(cl);
    }
    if (NArgs() >= 2 && Arg(2) && Arg(2)->tt == TT_STRING && !ArgStr(2).empty()) {
        std::lock_guard<std::recursive_mutex> mapLock(g_closureMapMutex);
        g_cclosureNames[cl] = ArgStr(2);
    }
    LRET(tvObj(cl, TT_FUNCTION));
}

static uint64_t g_gcBaseline = 0;
static bool g_gcArmed = false;

int __fastcall fn_ns_gc_collect(void*) {
    uint64_t L = CurL();
    if (L < 0x10000) LRET(tvBool(false));
    uint64_t g = 0, total = 0;
    __try { g = rd64(L + 0x20); } __except (EXCEPTION_EXECUTE_HANDLER) { LRET(tvBool(false)); }
    if (g < 0x10000) LRET(tvBool(false));
    __try { total = rd64(g + 0x8); } __except (EXCEPTION_EXECUTE_HANDLER) { LRET(tvBool(false)); }
    if (!g_gcBaseline) g_gcBaseline = total;
    uint8_t state = 0;
    __try { state = rd8(g + 0x11); } __except (EXCEPTION_EXECUTE_HANDLER) { LRET(tvBool(false)); }
    if (state != 0) LRET(tvBool(false));
    bool triggered = false;
    if (total >= g_gcBaseline + 0x100000ULL) {
        __try {
            *(volatile uint64_t*)g = 0;
            triggered = true;
        } __except (EXCEPTION_EXECUTE_HANDLER) { triggered = false; }
        if (triggered) g_gcBaseline = total;
    }
    LRET(tvBool(triggered));
}

int __fastcall fn_ns_get_cclosure_name(void*) {
    TValue* a = Arg(1);
    if (!a || a->tt != TT_FUNCTION) LRET(tvNil());
    std::lock_guard<std::recursive_mutex> mapLock(g_closureMapMutex);
    auto it = g_cclosureNames.find(a->val);
    if (it == g_cclosureNames.end()) LRET(tvNil());
    PushString(it->second);
    return 1;
}

// clonefunction: Lua closures get a true clone (same proto, shared upvalue refs);
// C closures are wrapped in a yieldable dispatcher C closure.
int __fastcall fn_clonefunction(void*) {
    TValue* a = Arg(1);
    if (!a || a->tt != TT_FUNCTION) return RaiseLuaError("clonefunction expects a function");
    uint64_t src = a->val;
    uint64_t out = 0;
    if (rd8(src + R::Closure_IsC) == 0) {
        out = CloneLuaClosureObject(src);
    } else {
        out = MakeWrapperClosure(src);
        if (out) {
            std::lock_guard<std::recursive_mutex> mapLock(g_closureMapMutex);
            g_closureDebugRef[out] = src;
        }
        if (out) {
            std::lock_guard<std::mutex> lk(g_stateMutex);
            g_ourClosures.push_back(out);
        }
    }
    if (!out) return RaiseLuaError("failed to clone function");
    LRET(tvObj(out, TT_FUNCTION));
}

// hookfunction(f, g): replace f's behavior with g; returns a backup of f's old behavior.
// Hook maps keyed by closure pointers can outlive a script closure that was never
// restored; clear an entry unless the closure still carries our hook marker.
static bool IsHookEntryLive(uint64_t f) {
    if (f < 0x10000) return false;
    std::lock_guard<std::recursive_mutex> mapLock(g_closureMapMutex);
    if (rd8(f + R::Closure_IsC) == 0)
        return g_hookProtos.find(rd64(f + R::Closure_Proto)) != g_hookProtos.end();
    return g_wrapStates.find(f) != g_wrapStates.end();
}

static void PruneStaleHook(uint64_t f) {
    std::lock_guard<std::recursive_mutex> mapLock(g_closureMapMutex);
    auto it = g_hookOriginal.find(f);
    if (it == g_hookOriginal.end()) return;
    if (IsHookEntryLive(f)) return;
    g_hookOriginal.erase(it);
    g_closureDebugRef.erase(f);
}

bool HookClosureInternal(uint64_t f, uint64_t gcl, uint64_t& backupOut) {
    std::lock_guard<std::recursive_mutex> mapLock(g_closureMapMutex);
    backupOut = 0;
    if (f < 0x10000 || gcl < 0x10000) return false;
    bool fLua = rd8(f + R::Closure_IsC) == 0;
    bool fWrap = g_wrapStates.find(f) != g_wrapStates.end();
    if (!fLua && !fWrap) return false;
    PruneStaleHook(f);
    uint64_t hookProto = fLua ? MakeHookDispatchProto(gcl) : 0;
    if (fLua && !hookProto) return false;
    uint64_t backup = CloneClosureBehavior(f);
    if (!backup) return false;
    if (g_hookOriginal.find(f) == g_hookOriginal.end()) {
        g_hookOriginal[f] = backup;
        g_closureDebugRef[f] = backup;
    } else if (g_closureDebugRef.find(f) == g_closureDebugRef.end()) {
        g_closureDebugRef[f] = backup;
    }
    if (fLua) {
        wr64(f + R::Closure_Proto, hookProto);
    } else {
        g_wrapStates[f].target = gcl;
    }
    backupOut = backup;
    return true;
}

int __fastcall fn_hookfunction(void*) {
    TValue* a = Arg(1);
    TValue* b = Arg(2);
    if (!a || !b || a->tt != TT_FUNCTION || b->tt != TT_FUNCTION)
        return RaiseLuaError("hookfunction expects two functions");
    uint64_t backup = 0;
    if (!HookClosureInternal(a->val, b->val, backup))
        return RaiseLuaError("hookfunction cannot hook this closure");
    LRET(tvObj(backup, TT_FUNCTION));
}

int __fastcall fn_restorefunction(void*) {
    TValue* a = Arg(1);
    if (!a || a->tt != TT_FUNCTION) return RaiseLuaError("restorefunction expects a function");
    std::lock_guard<std::recursive_mutex> mapLock(g_closureMapMutex);
    uint64_t f = a->val;
    PruneStaleHook(f);
    auto it = g_hookOriginal.find(f);
    if (it == g_hookOriginal.end()) return RaiseLuaError("function is not hooked");
    uint64_t orig = it->second;
    if (rd8(f + R::Closure_IsC) == 0 && orig && rd8(orig + R::Closure_IsC) == 0) {
        wr64(f + R::Closure_Env, rd64(orig + R::Closure_Env));
        wr64(f + R::Closure_Proto, rd64(orig + R::Closure_Proto));
        uint8_t nups = rd8(orig + 0x06);
        wr8(f + 0x06, nups);
        wr8(f + 0x03, rd8(orig + 0x03));
        wr8(f + 0x04, rd8(orig + 0x04));
        for (uint8_t i = 0; i < nups && i < 32; ++i)
            *(TValue*)(f + 0x20 + (uint64_t)i * 16) = *(TValue*)(orig + 0x20 + (uint64_t)i * 16);
    } else if (g_wrapStates.find(f) != g_wrapStates.end()) {
        auto oit = g_wrapStates.find(orig);
        g_wrapStates[f].target = (oit != g_wrapStates.end()) ? oit->second.target : orig;
    }
    g_hookOriginal.erase(f);
    g_closureDebugRef.erase(f);
    LRET(tvBool(true));
}

int __fastcall fn_isfunctionhooked(void*) {
    TValue* a = Arg(1);
    if (!a || a->tt != TT_FUNCTION) LRET(tvBool(false));
    std::lock_guard<std::recursive_mutex> mapLock(g_closureMapMutex);
    PruneStaleHook(a->val);
    LRET(tvBool(g_hookOriginal.find(a->val) != g_hookOriginal.end()));
}

int __fastcall fn_ns_debug_override(void*) {
    TValue* a = Arg(1);
    if (!a || a->tt != TT_FUNCTION) LRET(tvNil());
    std::lock_guard<std::recursive_mutex> mapLock(g_closureMapMutex);
    uint64_t f = a->val;
    auto it = g_closureDebugRef.find(f);
    if (it == g_closureDebugRef.end()) LRET(tvNil());
    bool stale = false;
    if (rd8(f + R::Closure_IsC) == 0) {
        stale = g_hookProtos.find(rd64(f + R::Closure_Proto)) == g_hookProtos.end();
    } else {
        stale = g_wrapStates.find(f) == g_wrapStates.end();
    }
    if (stale) {
        g_closureDebugRef.erase(it);
        g_hookOriginal.erase(f);
        LRET(tvNil());
    }
    LRET(tvObj(it->second, TT_FUNCTION));
}

bool GetCClosureNameLookup(uint64_t cl, std::string& out) {
    std::lock_guard<std::recursive_mutex> mapLock(g_closureMapMutex);
    auto it = g_cclosureNames.find(cl);
    if (it == g_cclosureNames.end()) return false;
    out = it->second;
    return true;
}

uint64_t GetClosureDebugOverrideChecked(uint64_t f) {
    std::lock_guard<std::recursive_mutex> mapLock(g_closureMapMutex);
    auto it = g_closureDebugRef.find(f);
    if (it == g_closureDebugRef.end()) return 0;
    bool stale = false;
    if (rd8(f + R::Closure_IsC) == 0) {
        stale = g_hookProtos.find(rd64(f + R::Closure_Proto)) == g_hookProtos.end();
    } else {
        stale = g_wrapStates.find(f) == g_wrapStates.end();
    }
    if (stale) {
        g_closureDebugRef.erase(it);
        g_hookOriginal.erase(f);
        return 0;
    }
    return it->second;
}

int __fastcall fn_ns_set_helper(void*) {
    TValue* nameArg = Arg(1);
    TValue* fnArg = Arg(2);
    if (!nameArg || nameArg->tt != TT_STRING || !fnArg || fnArg->tt != TT_FUNCTION) LRET(tvBool(false));
    std::string helperName = ArgStr(1);
    {
        std::lock_guard<std::recursive_mutex> hl(g_helpersMutex);
        g_helpers[helperName] = fnArg->val;
    }
    LRET(tvBool(true));
}

int __fastcall fn_ns_game_index(void*) {
    TValue* obj = Arg(1);
    TValue* key = Arg(2);
    if (!key || key->tt != TT_STRING)
        return RaiseLuaError("invalid argument #2 to 'index' (string expected)");
    TValue objv = obj ? *obj : tvNil();
    std::vector<TValue> rr;
    if (!CallHelper("game_index_dispatch", { objv, *key }, rr)) LRET(tvNil());
    for (auto& v : rr) PushTV(v);
    return (int)rr.size();
}

int __fastcall fn_ns_clear_namecall(void*) {
    uint64_t L = CurL();
    if (L > 0x10000) wr64(L + 0x68, 0);
    return 0;
}

int __fastcall fn_getreg(void*) {
    uint64_t L = CurL();
    if (L < 0x10000) LRET(tvNil());
    uint64_t global = rd64(L + 0x20);
    if (global < 0x10000) LRET(tvNil());
    __try {
        TValue reg = *(TValue*)(global + 0x620);
        if (reg.tt == TT_TABLE && reg.val > 0x10000) LRET(reg);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    LRET(tvNil());
}

static uint64_t GcReadQword(uint64_t a) {
    uint64_t v = 0;
    __try { v = *(volatile uint64_t*)a; } __except (EXCEPTION_EXECUTE_HANDLER) { v = 0; }
    return v;
}

static uint8_t GcReadByte(uint64_t a) {
    uint8_t v = 0;
    __try { v = *(volatile uint8_t*)a; } __except (EXCEPTION_EXECUTE_HANDLER) { v = 0; }
    return v;
}

static bool GcPageInfo(uint64_t p, uint32_t& pageSize, uint32_t& blockSize) {
    pageSize = blockSize = 0;
    if (p < 0x10000 || (p & 0xFFF) != 0) return false;
    bool ok = false;
    __try {
        uint32_t ps = *(volatile uint32_t*)(p + 0x20);
        uint32_t bs = *(volatile uint32_t*)(p + 0x24);
        if (bs >= 8 && bs <= 2048 && ps >= 0x1000 && ps <= 0x100000) {
            pageSize = ps;
            blockSize = bs;
            ok = true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    return ok;
}

// Walks the Lua state's GC page lists (freegcopages[36] at gs+0x78 and the
// allgcopages list head at gs+0x1B8). Each page has a 0x40-byte header followed
// by fixed-size blocks; GC blocks keep their GC header (tt at +0) even when
// free (tt=0), so scanning for live type bytes yields every allocated object.
template <typename Fn>
static void ForEachGcBlock(uint64_t L, Fn&& fn, size_t cap = 262144) {
    uint64_t gs = GcReadQword(L + 0x20);
    if (gs < 0x10000) return;
    std::unordered_set<uint64_t> seen;
    std::vector<uint64_t> pages;
    std::vector<uint64_t> work;
    auto addPage = [&](uint64_t p) {
        uint32_t ps = 0, bs = 0;
        if (!GcPageInfo(p, ps, bs)) return;
        if (seen.insert(p).second) {
            pages.push_back(p);
            work.push_back(p);
        }
    };
    for (int i = 0; i < 36; ++i) addPage(GcReadQword(gs + 0x78 + (uint64_t)i * 8));
    for (uint64_t off = 0x1A0; off <= 0x1D0; off += 8) addPage(GcReadQword(gs + off));
    while (!work.empty()) {
        uint64_t p = work.back();
        work.pop_back();
        for (int l = 0; l < 4; ++l) addPage(GcReadQword(p + (uint64_t)l * 8));
    }
    size_t visited = 0;
    for (uint64_t p : pages) {
        uint32_t ps = 0, bs = 0;
        if (!GcPageInfo(p, ps, bs)) continue;
        uint64_t pageBytes = (uint64_t)ps + 0x18ULL;
        if (pageBytes < 0x1000 || pageBytes > 0x40000 || (pageBytes & 0xFFF) != 0) continue;
        if (pageBytes <= 0x40) continue;
        uint64_t count = (pageBytes - 0x40) / bs;
        if (count > 8192) count = 8192;
        for (uint64_t i = 0; i < count; ++i) {
            uint64_t block = p + 0x40 + i * (uint64_t)bs;
            uint8_t tt = GcReadByte(block);
            if (tt) {
                if (!fn(block, tt)) return;
                if (++visited >= cap) return;
            }
        }
    }
}

std::vector<uint64_t> GcCollectBlocksOfType(uint64_t L, uint8_t type) {
    std::vector<uint64_t> out;
    if (L < 0x10000) return out;
    ForEachGcBlock(L, [&](uint64_t block, uint8_t tt) -> bool {
        if (tt == type) out.push_back(block);
        return out.size() < 262144;
    });
    return out;
}

static void ScanGcHeapRaw(uint64_t L, bool includeTables, std::vector<TValue>& out) {
    out.clear();
    if (L < 0x10000) return;
    ForEachGcBlock(L, [&](uint64_t block, uint8_t tt) -> bool {
        if (tt == TT_FUNCTION) {
            out.push_back(tvObj(block, TT_FUNCTION));
        } else if (includeTables && tt == TT_TABLE) {
            out.push_back(tvObj(block, TT_TABLE));
        }
        return out.size() < 262144;
    });
}

int __fastcall fn_ns_scan_gc(void*) {
    TValue* arg = Arg(1);
    bool includeTables = arg && arg->tt != TT_NIL && !(arg->tt == TT_BOOL && (uint32_t)arg->val == 0);
    uint64_t L = CurL();
    if (L < 0x10000) LRET(tvNil());
    std::vector<TValue> vals;
    vals.reserve(16384);
    ScanGcHeapRaw(L, includeTables, vals);
    if (vals.empty()) {
        // Defensive fallback for an unexpected GC layout: scan live Lua stack frames.
        std::vector<TValue> stackVals(8192);
        int count = ScanGcRaw(L, includeTables, stackVals.data(), (int)stackVals.size());
        vals.assign(stackVals.begin(), stackVals.begin() + count);
    }
    std::vector<TValue> rr;
    if (!CallHelper("list_build", { tvNum(0) }, rr) || rr.empty() || rr[0].tt != TT_TABLE) LRET(tvNil());
    TValue tbl = rr[0];
    size_t mark = TopOff();
    PushTV(tbl); // keep table rooted across helper calls
    EnsureLuaStack(L, 256);
    const size_t kBatch = 200;
    for (size_t off = 0; off < vals.size(); off += kBatch) {
        size_t n = (std::min)(kBatch, vals.size() - off);
        std::vector<TValue> args;
        args.reserve(n + 2);
        args.push_back(tbl);
        args.push_back(tvNum((double)n));
        for (size_t i = 0; i < n; ++i) args.push_back(vals[off + i]);
        std::vector<TValue> ar;
        if (!CallHelper("list_append", args, ar)) break;
    }
    RestoreTopOff(mark);
    LRET(tbl);
}

static uint64_t GcSafePtr(uint64_t a) {
    uint64_t v = 0;
    if (a < 0x10000) return 0;
    __try { v = *(volatile uint64_t*)a; } __except (EXCEPTION_EXECUTE_HANDLER) { v = 0; }
    return v;
}

static uint8_t GcSafeByte(uint64_t a) {
    uint8_t v = 0;
    if (a < 0x10000) return 0;
    __try { v = *(volatile uint8_t*)a; } __except (EXCEPTION_EXECUTE_HANDLER) { v = 0; }
    return v;
}

static std::string GcInstanceClassName(uint64_t inst) {
    uint64_t cls = Reflection::SafeReadPtr(inst + Instance::ClassDescriptor);
    if (!cls) return "";
    uint64_t nameObj = Reflection::SafeReadPtr(cls + 0x8);
    if (!nameObj) return "";
    return Reflection::ReadNativeString(nameObj);
}

static bool IsKnownScriptClass(const std::string& cls) {
    return cls == "LocalScript" || cls == "ModuleScript" || cls == "Script";
}

static bool IsLoadedModuleRaw(uint64_t inst) {
    if (inst < 0x10000) return false;
    uint64_t owner = GcSafePtr(inst + R::ModuleGlobalState);
    if ((owner & ~7ULL) != 0) {
        if (GcSafeByte(inst + R::ModuleState) == 3) return true;
    }
    uint64_t addr = GcSafePtr(inst + R::ModuleSharedStates) & ~7ULL;
    if (!addr) return false;
    uint64_t sentinel = GcSafePtr(addr + 0x8);
    uint64_t count = GcSafePtr(addr + 0x10);
    if (!sentinel || count > 1048576ULL) return false;
    uint64_t node = GcSafePtr(sentinel);
    for (uint64_t i = 0; i < count && node && node != sentinel; ++i) {
        if (GcSafePtr(node + 0x10) && GcSafeByte(node + 0x18) == 3) return true;
        node = GcSafePtr(node);
    }
    return false;
}

static void GcScanInstancesRaw(uint64_t L, int mode, std::vector<TValue>& out) {
    out.clear();
    if (L < 0x10000) return;
    std::unordered_set<uint64_t> runningScripts;
    if (mode == 4) {
        auto threads = GcCollectBlocksOfType(L, TT_THREAD);
        for (uint64_t th : threads) {
            uint64_t extra = GcSafePtr(th + R::L_Extra);
            if (extra < 0x10000) continue;
            uint64_t script = GcSafePtr(extra + R::ExtraSpaceSourcePtr);
            if (script > 0x10000) runningScripts.insert(script);
        }
        if (runningScripts.empty()) return;
    }
    auto blocks = GcCollectBlocksOfType(L, TT_USERDATA);
    std::unordered_set<uint64_t> seen;
    seen.reserve(blocks.size());
    for (uint64_t block : blocks) {
        TValue tv = tvObj(block, TT_USERDATA);
        uint64_t inst = 0;
        if (!TryGetInstance(tv, inst) || !inst) continue;
        if (!seen.insert(inst).second) continue;
        std::string cls;
        if (mode == 2) {
            cls = GcInstanceClassName(inst);
            if (!IsKnownScriptClass(cls)) continue;
        } else if (mode == 3) {
            cls = GcInstanceClassName(inst);
            if (cls != "ModuleScript" || !IsLoadedModuleRaw(inst)) continue;
        } else if (mode == 4) {
            if (!runningScripts.count(inst)) continue;
            cls = GcInstanceClassName(inst);
            if (!IsKnownScriptClass(cls)) continue;
        } else if (mode == 5) {
            cls = GcInstanceClassName(inst);
            if (cls != "Actor") continue;
        } else if (mode == 1) {
            if (GcSafePtr(inst + R::ParentOff) != 0) continue;
        }
        out.push_back(tv);
    }
}

static bool PushBatchedTable(const std::vector<TValue>& vals) {
    uint64_t L = CurL();
    std::vector<TValue> rr;
    if (!CallHelper("list_build", { tvNum(0) }, rr) || rr.empty() || rr[0].tt != TT_TABLE) return false;
    TValue tbl = rr[0];
    size_t mark = TopOff();
    PushTV(tbl);
    EnsureLuaStack(L, 260);
    const size_t kBatch = 200;
    for (size_t off = 0; off < vals.size(); off += kBatch) {
        size_t n = (std::min)(kBatch, vals.size() - off);
        std::vector<TValue> args;
        args.reserve(n + 2);
        args.push_back(tbl);
        args.push_back(tvNum((double)n));
        for (size_t i = 0; i < n; ++i) args.push_back(vals[off + i]);
        std::vector<TValue> ar;
        if (!CallHelper("list_append", args, ar)) break;
    }
    RestoreTopOff(mark);
    PushTV(tbl);
    return true;
}

int __fastcall fn_ns_scan_instances(void*) {
    int mode = 0;
    if (TValue* ma = Arg(1)) {
        if (ma->tt == TT_NUMBER) { double d = 0; memcpy(&d, &ma->val, 8); mode = (int)d; }
    }
    uint64_t L = CurL();
    if (L < 0x10000) LRET(tvNil());
    std::vector<TValue> vals;
    vals.reserve(1024);
    GcScanInstancesRaw(L, mode, vals);
    if (!PushBatchedTable(vals)) LRET(tvNil());
    return 1;
}

static uint64_t GcFindInstanceUserdataBlock(uint64_t L, uint64_t instPtr) {
    auto blocks = GcCollectBlocksOfType(L, TT_USERDATA);
    for (uint64_t block : blocks) {
        TValue tv = tvObj(block, TT_USERDATA);
        uint64_t inst = 0;
        if (TryGetInstance(tv, inst) && inst == instPtr) return block;
    }
    return 0;
}

int __fastcall fn_getcallingscript(void*) {
    uint64_t L = CurL();
    if (L < 0x10000) LRET(tvNil());
    uint64_t baseCi = GcSafePtr(L + R::L_BaseCi);
    uint64_t ci = GcSafePtr(L + R::L_Ci);
    if (baseCi > 0x10000 && ci >= baseCi && ((ci - baseCi) / R::Ci_Size) < 2048) {
        size_t mark = TopOff();
        PushString("script");
        TValue key = *(TValue*)(LTop() - 16);
        for (uint64_t f = ci; f >= baseCi; f -= R::Ci_Size) {
            uint64_t fslot = GcSafePtr(f + R::Ci_Func);
            if (fslot > 0x10000) {
                TValue fv = *(TValue*)fslot;
                if (fv.tt == TT_FUNCTION && fv.val > 0x10000 && rd8(fv.val + R::Closure_IsC) == 0) {
                    uint64_t env = rd64(fv.val + R::Closure_Env);
                    if (env > 0x10000) {
                        std::vector<TValue> rr;
                        if (CallHelper("rawget_key", { tvObj(env, TT_TABLE), key }, rr) && !rr.empty() &&
                            rr[0].tt == TT_USERDATA) {
                            uint64_t inst = 0;
                            if (TryGetInstance(rr[0], inst) && inst) {
                                RestoreTopOff(mark);
                                LRET(rr[0]);
                            }
                        }
                    }
                }
            }
            if (f == baseCi) break;
        }
        RestoreTopOff(mark);
    }
    uint64_t extra = GcSafePtr(L + R::L_Extra);
    if (extra > 0x10000) {
        uint64_t script = GcSafePtr(extra + R::ExtraSpaceSourcePtr);
        if (script > 0x10000) {
            std::string cls = GcInstanceClassName(script);
            if (IsKnownScriptClass(cls)) {
                uint64_t block = GcFindInstanceUserdataBlock(L, script);
                if (block) LRET(tvObj(block, TT_USERDATA));
            }
        }
    }
    LRET(tvNil());
}

int __fastcall fn_getfunctionhash(void*) {
    TValue* a = Arg(1);
    if (!a || a->tt != TT_FUNCTION || a->val < 0x10000) LRET(tvNil());
    uint64_t cl = a->val;
    std::string material;
    bool isC = rd8(cl + R::Closure_IsC) != 0;
    if (isC) return RaiseLuaError("getfunctionhash expects a Lua closure");
    {
        uint64_t proto = rd64(cl + Closure::Proto);
        if (proto < 0x10000) LRET(tvNil());
        material = "L";
        auto push32 = [&](uint32_t v) { material.append((const char*)&v, 4); };
        push32(rd8(proto + Proto::NumParams));
        push32(rd8(proto + Proto::IsVarArg));
        push32(rd8(proto + Proto::Nups));
        int sizecode = ProtoSizeCode(proto);
        uint64_t code = ProtoCode(proto);
        if (sizecode > 0 && sizecode < (1 << 20) && code > 0x10000) {
            push32((uint32_t)sizecode);
            size_t start = material.size();
            material.resize(start + (size_t)sizecode * 4);
            if (!SafeMemcpyTo(&material[start], code, (size_t)sizecode * 4)) material.resize(start);
        }
        int sizek = ProtoSizeK(proto);
        uint64_t k = ProtoConsts(proto);
        if (sizek > 0 && sizek < 65536 && k > 0x10000) {
            push32((uint32_t)sizek);
            for (int i = 0; i < sizek; ++i) {
                TValue kv = *(TValue*)(k + (uint64_t)i * 16);
                material.push_back((char)kv.tt);
                if (kv.tt == TT_STRING) {
                    std::string s = ReadTString(kv.val);
                    material.append(s);
                    material.push_back('\0');
                } else if (kv.tt == TT_NUMBER || kv.tt == TT_BOOL || kv.tt == TT_LIGHTUD) {
                    material.append((const char*)&kv.val, 8);
                }
            }
        }
        // include upvalue values so closures with different captured data differ
        int nups = rd8(cl + Closure::Nupvalues);
        for (int i = 1; i <= nups; ++i) {
            bool ok = false;
            TValue uv = RBXVM::ReadUpvalueSlot(cl, i, &ok);
            if (!ok) continue;
            material.push_back((char)uv.tt);
            if (uv.tt == TT_STRING) material.append(ReadTString(uv.val));
            else material.append((const char*)&uv.val, 8);
        }
    }
    std::string hex;
    if (!ComputeHash("sha384", material, hex)) hex.clear();
    if (hex.empty()) LRET(tvNil());
    PushString(hex);
    return 1;
}

int __fastcall fn_loadstring(void*) {
    std::string src = ArgStr(1);
    std::string name = ArgIsNil(2) ? "=loadstring" : ArgStr(2);
    std::string bc, err;
    if (!CompileSource(src, bc, err)) {
        PushTV(tvNil());
        PushString(err);
        return 2;
    }
    uint64_t L = CurL();
    uint64_t stack0 = rd64(L + R::L_Stack);
    uint64_t top = LTop(), base = LBase();
    size_t topOff = (size_t)(top - stack0);
    uint64_t chunkEnv = CallerLuaEnv();
    if (name == "=FlowAuthRuntime" && g_lua.runtimeEnv > 0x10000) chunkEnv = g_lua.runtimeEnv;
    *(TValue*)top = tvObj(chunkEnv, TT_TABLE);
    wr64(L + R::L_Top, top + 16);
    int envIdx = (int)((top - base) / 16) + 1;
    std::vector<uint8_t> blob(8 + bc.size());
    uint64_t magic = R::BytecodeMagic;
    memcpy(blob.data(), &magic, 8);
    memcpy(blob.data() + 8, bc.data(), bc.size());
    struct Blob { const void* data; size_t size; } bl{ blob.data(), blob.size() };
    int st = RawLoad((void*)L, &bl, name.c_str(), envIdx);
    uint64_t nt = LTop();
    uint64_t topN = rd64(L + R::L_Stack) + topOff;
    if (st == 0) {
        TValue closure = *(TValue*)(nt - 16);
        RewriteLoadedChunkOpcodes(closure);
        *(TValue*)topN = closure;
        wr64(L + R::L_Top, topN + 16);
        return 1;
    }
    TValue ev{};
    if (nt >= rd64(L + R::L_Stack) + 16) ev = *(TValue*)(nt - 16);
    wr64(L + R::L_Top, topN);
    PushTV(tvNil());
    PushTV(ev.tt == TT_STRING ? ev : MakeString("compile error"));
    return 2;
}

void ResetCoreApiState() {
    std::lock_guard<std::recursive_mutex> mapLock(g_closureMapMutex);
    g_hookProtos.clear();
    g_cclosureNames.clear();
    g_gcBaseline = 0;
    g_gcArmed = false;
}
