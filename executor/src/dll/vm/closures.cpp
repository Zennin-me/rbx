#include "closures.hpp"
#include <algorithm>
#include <cstring>
#include "call_helpers.hpp"
#include "../logging/logging.hpp"

std::vector<uint64_t> g_closurePool;
std::vector<uint64_t> g_luaClosurePool;
std::mutex g_closurePoolMutex;
std::recursive_mutex g_closureMapMutex;
uint64_t g_root = 0;
std::unordered_map<uint64_t, LuaCFn> g_closureFns;
std::mutex g_closureFnMutex;
std::unordered_map<uint64_t, uint64_t> g_wrapTargets;
std::unordered_map<uint64_t, WrapState> g_wrapStates;
std::unordered_map<uint64_t, NativeHookState> g_nativeHooks;
std::unordered_map<uint64_t, uint64_t> g_nativeHookFrames; // raw backup closure -> hooked target
std::unordered_map<uint64_t, uint64_t> g_closureDebugRef;
std::unordered_map<uint64_t, uint64_t> g_hookOriginal;
uint64_t g_dispatchProto = 0;

static const char* kRootPut =
    "local a = table.pack(...); local root = a[1]; for i = 2, a.n do root[#root + 1] = a[i] end; return #root";

static uint64_t SafeCurrentClosure(uint64_t L) {
    __try { uint64_t ci = rd64(L + R::L_Ci); return rd64(rd64(ci + R::Ci_Func)); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

static int __fastcall CClosureTrampoline(void* Lv) {
    uint64_t L = (uint64_t)Lv;
    // A previous ScriptContext's Lua state may still run teardown callbacks
    // for a short time after a teleport/game swap. Never dispatch executor C
    // closures into an inactive state: mixing two Lua states or reading the
    // cleared active env corrupts the VM.
    ApiCallGuard apiGuard(L);
    if (!apiGuard.ok) {
        // Returning one nil result keeps the dying state's stack balanced
        // without ever reading executor globals from a foreign state.
        uint64_t top = rd64(L + R::L_Top);
        *(TValue*)top = tvNil();
        wr64(L + R::L_Top, top + 16);
        return 1;
    }
    uint64_t cl = SafeCurrentClosure(L);
    LuaCFn fn = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_closureFnMutex);
        auto it = g_closureFns.find(cl);
        if (it != g_closureFns.end()) fn = it->second;
    }
    if (!fn) return 0;
    struct CCallScope {
        uint64_t prevL, prevTop;
        CCallScope(uint64_t L) : prevL(g_cCallL), prevTop(g_cArgTop) {
            g_cCallL = L;
            g_cArgTop = rd64(L + R::L_Top);
        }
        ~CCallScope() {
            g_cCallL = prevL;
            g_cArgTop = prevTop;
        }
    } scope(L);
    ElevateThreadCaps(L, false);
    return fn(Lv);
}

bool RootClosures(const std::vector<uint64_t>& closures) {
    std::lock_guard<std::recursive_mutex> mapLock(g_closureMapMutex);
    if (!g_root || closures.empty()) return true;
    if (!EnsureLuaStack(CurL(), (int)closures.size() + 8)) return false;
    size_t mark = TopOff();
    PushTV(tvObj(g_root, TT_TABLE));
    std::vector<TValue> args;
    args.push_back(tvObj(g_root, TT_TABLE));
    for (uint64_t c : closures) {
        TValue tv = tvObj(c, TT_FUNCTION);
        PushTV(tv);
        args.push_back(tv);
    }
    RestoreTopOff(mark);
    std::vector<TValue> rr;
    std::string err;
    return RunSync(kRootPut, "=ns_rootput", g_lua.gt, args, rr, err);
}

bool RootLuaValue(const TValue& value) {
    std::lock_guard<std::recursive_mutex> mapLock(g_closureMapMutex);
    if (!g_root) return false;
    std::vector<TValue> args = { tvObj(g_root, TT_TABLE), value };
    std::vector<TValue> rr;
    std::string err;
    return RunSync(kRootPut, "=ns_rootput", g_lua.gt, args, rr, err);
}

bool HarvestClosures(size_t count) {
    while (g_closurePool.size() < count) {
        size_t batch = std::min<size_t>(16, count - g_closurePool.size());
        std::vector<TValue> res;
        std::string err;
        std::string src = "local n = ...; local t = {}; for i = 1, n do t[i] = string.gmatch(\"abc\", \".\") end; return table.unpack(t)";
        if (!RunSync(src, "=harvest", g_lua.gt, { tvNum((double)batch) }, res, err)) {
            logf("harvest failed: %s", err.c_str());
            return false;
        }
        std::vector<uint64_t> added;
        for (auto& tv : res) {
            if (tv.tt != TT_FUNCTION || !tv.val) continue;
            uint64_t cl = tv.val;
            wr64(cl + R::Closure_Env, g_lua.env);
            g_closurePool.push_back(cl);
            added.push_back(cl);
        }
        if (added.empty()) return false;
        RootClosures(added);
    }
    return g_closurePool.size() >= count;
}

bool ReplenishClosures(size_t count) {
    for (;;) {
        size_t have = 0;
        {
            std::lock_guard<std::mutex> lk(g_closurePoolMutex);
            have = g_closurePool.size();
        }
        if (have >= count) return true;
        size_t batch = std::min<size_t>(16, count - have);
        std::vector<TValue> res;
        if (!CallHelper("harvest_closures", { tvNum((double)batch) }, res)) {
            logf("replenish harvest failed");
            return false;
        }
        std::vector<uint64_t> added;
        for (auto& tv : res) {
            if (tv.tt != TT_FUNCTION || tv.val < 0x10000) continue;
            wr64(tv.val + R::Closure_Env, g_lua.env);
            added.push_back(tv.val);
        }
        if (added.empty()) return false;
        std::lock_guard<std::mutex> lk(g_closurePoolMutex);
        for (uint64_t cl : added) g_closurePool.push_back(cl);
    }
}

uint64_t TakeClosure(LuaCFn fn) {
    uint64_t cl = 0;
    {
        std::lock_guard<std::mutex> lk(g_closurePoolMutex);
        if (!g_closurePool.empty()) {
            cl = g_closurePool.back();
            g_closurePool.pop_back();
        }
    }
    if (!cl) {
        if (!ReplenishClosures(16)) return 0;
        std::lock_guard<std::mutex> lk(g_closurePoolMutex);
        if (g_closurePool.empty()) return 0;
        cl = g_closurePool.back();
        g_closurePool.pop_back();
    }
    {
        std::lock_guard<std::mutex> lk2(g_closureFnMutex);
        g_closureFns[cl] = fn;
    }
    { std::lock_guard<std::recursive_mutex> mapLock(g_closureMapMutex); g_wrapStates.erase(cl); }
    // C closure layout (0.751): +0x18 debugname, +0x20 cont (VM2 encoded), +0x28 f.
    wr64(cl + 0x18, 0);
    wr64(cl + 0x20, cl + 0x20); // encoded null continuation
    *(uint64_t*)(cl + R::Closure_CFn) = (uint64_t)&CClosureTrampoline;
    return cl;
}

TValue MakeCFn(LuaCFn fn) {
    uint64_t cl = TakeClosure(fn);
    return cl ? tvObj(cl, TT_FUNCTION) : tvNil();
}

bool IsWrapperClosure(uint64_t cl) {
    if (!cl) return false;
    std::lock_guard<std::recursive_mutex> mapLock(g_closureMapMutex);
    return g_wrapStates.find(cl) != g_wrapStates.end();
}

uint64_t GetClosureDebugRef(uint64_t cl) {
    std::lock_guard<std::recursive_mutex> mapLock(g_closureMapMutex);
    auto it = g_closureDebugRef.find(cl);
    return it == g_closureDebugRef.end() ? 0 : it->second;
}

uint64_t GetNativeHookFrameOrigin(uint64_t cl) {
    if (cl < 0x10000) return 0;
    std::lock_guard<std::recursive_mutex> mapLock(g_closureMapMutex);
    auto it = g_nativeHookFrames.find(cl);
    if (it == g_nativeHookFrames.end()) return 0;
    uint64_t target = it->second;
    auto nh = g_nativeHooks.find(target);
    if (nh == g_nativeHooks.end()) return 0;
    return target;
}

uint64_t MakeWrapperClosure(uint64_t target) {
    if (!target) return 0;
    uint64_t cl = TakeClosure(WrapDispatch);
    if (!cl) return 0;
    {
        std::lock_guard<std::recursive_mutex> mapLock(g_closureMapMutex);
        g_wrapStates[cl].target = target;
    }
    // Keep the wrapped closure alive through the persistent root table so GC
    // never collects a target that has no remaining Lua reference (e.g.
    // bootstrap-created wrappers).
    {
        std::vector<TValue> rr;
        CallHelper("root_keep", { tvObj(target, TT_FUNCTION) }, rr);
    }
    // Yieldable C closure: continuation pointer uses CLOSURE_CONT_ENC VM2 (field - value).
    uint64_t fieldAddr = cl + 0x20;
    wr64(fieldAddr, fieldAddr - (uint64_t)&WrapContinuation);
    return cl;
}

uint64_t NewBlankClosure() {
    std::vector<TValue> rr;
    if (!CallHelper("new_blank_closure", { tvNum(0) }, rr) || rr.empty() || rr[0].tt != TT_FUNCTION || rr[0].val < 0x10000)
        return 0;
    if (rd8(rr[0].val + 0x06) != 32) return 0;
    if (rd8(rr[0].val + R::Closure_IsC) != 0) return 0;
    return rr[0].val;
}

bool RootFreshClosure(uint64_t cl) {
    if (!cl) return false;
    if (!EnsureLuaStack(CurL(), 4)) return false;
    size_t mark = TopOff();
    PushTV(tvObj(cl, TT_FUNCTION));
    bool ok = RootClosures({ cl });
    RestoreTopOff(mark);
    return ok;
}

uint64_t CloneLuaClosureObject(uint64_t target) {
    if (!target || rd8(target + R::Closure_IsC) != 0) return 0;
    // Always clone into a freshly allocated closure (current white); a pooled
    // closure may already be black in an active GC cycle and assigning Proto/Env
    // fields to it without a write barrier can let the collector free them.
    uint64_t cl = NewBlankClosure();
    if (!cl) return 0;
    // Keep the fresh closure reachable from the Lua stack until it is rooted in
    // g_root; rooting executes Lua code, so the stack protects it if GC steps.
    if (!EnsureLuaStack(CurL(), 4)) return 0;
    size_t mark = TopOff();
    PushTV(tvObj(cl, TT_FUNCTION));
    uint64_t env = rd64(target + R::Closure_Env);
    uint64_t proto = rd64(target + R::Closure_Proto);
    uint8_t nups = rd8(target + 0x06);
    if (nups > 32) nups = 32;
    wr64(cl + R::Closure_Env, env);
    wr64(cl + R::Closure_Proto, proto);
    wr8(cl + 0x06, nups);
    wr8(cl + 0x03, rd8(target + 0x03)); // stacksize
    wr8(cl + 0x04, rd8(target + 0x04)); // preload
    for (uint8_t i = 0; i < nups; ++i) {
        TValue uv = *(TValue*)(target + 0x20 + (uint64_t)i * 16);
        *(TValue*)(cl + 0x20 + (uint64_t)i * 16) = uv;
    }
    bool ok = RootFreshClosure(cl);
    RestoreTopOff(mark);
    return ok ? cl : 0;
}

uint64_t GetCClosureTrampoline() { return (uint64_t)&CClosureTrampoline; }

uint64_t RawCloneCClosure(uint64_t target) {
    if (target < 0x10000 || rd8(target + R::Closure_IsC) == 0) return 0;
    uint8_t nups = rd8(target + 0x06);
    if (nups > 3) return 0; // pooled closures carry three upvalue slots
    uint64_t cl = 0;
    {
        std::lock_guard<std::mutex> lk(g_closurePoolMutex);
        if (!g_closurePool.empty()) {
            cl = g_closurePool.back();
            g_closurePool.pop_back();
        }
    }
    if (!cl) {
        if (!ReplenishClosures(16)) return 0;
        std::lock_guard<std::mutex> lk(g_closurePoolMutex);
        if (g_closurePool.empty()) return 0;
        cl = g_closurePool.back();
        g_closurePool.pop_back();
    }
    uint64_t env = rd64(target + 0x10);
    uint64_t debugName = rd64(target + 0x18);
    uint64_t rawCont = rd64(target + 0x20);
    uint64_t contPtr = (target + 0x20) - rawCont;
    uint64_t cfn = rd64(target + R::Closure_CFn);
    wr8(cl + 0x05, 1);            // isC
    wr8(cl + 0x06, nups);
    wr64(cl + 0x10, env);
    wr64(cl + 0x18, debugName);
    wr64(cl + 0x20, (cl + 0x20) - contPtr);
    wr64(cl + R::Closure_CFn, cfn);
    for (uint8_t i = 0; i < nups; ++i) {
        *(TValue*)(cl + 0x30 + (uint64_t)i * 16) = *(TValue*)(target + 0x30 + (uint64_t)i * 16);
    }
    if (cfn == (uint64_t)&CClosureTrampoline) {
        LuaCFn fn = nullptr;
        {
            std::lock_guard<std::mutex> lk(g_closureFnMutex);
            auto it = g_closureFns.find(target);
            if (it != g_closureFns.end()) fn = it->second;
        }
        if (!fn) return 0;
        std::lock_guard<std::mutex> lk(g_closureFnMutex);
        g_closureFns[cl] = fn;
    }
    return cl;
}

uint64_t CloneClosureBehavior(uint64_t target) {
    if (!target) return 0;
    if (rd8(target + R::Closure_IsC) == 0) return CloneLuaClosureObject(target);
    {
        std::lock_guard<std::recursive_mutex> mapLock(g_closureMapMutex);
        auto it = g_wrapStates.find(target);
        if (it != g_wrapStates.end()) return MakeWrapperClosure(it->second.target);
        auto nh = g_nativeHooks.find(target);
        if (nh != g_nativeHooks.end() && nh->second.currentHook)
            return MakeWrapperClosure(nh->second.currentHook);
    }
    return RawCloneCClosure(target);
}

// Continuation invoked on resume after a yield inside a wrapper target.
int __fastcall WrapContinuation(void* Lv, int status) {
    uint64_t L = (uint64_t)Lv;
    if (status != 0) return 0;
    uint64_t ci = rd64(L + R::L_Ci);
    if (ci < 0x10000) return 0;
    uint64_t start = rd64(ci + 0x10); // ci->top was set to the pushed function slot on yield
    uint64_t top = rd64(L + R::L_Top);
    if (start < 0x10000 || top < start) return 0;
    uint64_t n = (top - start) / 16;
    if (n > 1000) n = 1000;
    return (int)n;
}

static int CallClosureInPlace(uint64_t L, uint64_t target) {
    if (!target) return 0;
    uint64_t stack0 = rd64(L + R::L_Stack);
    uint64_t top = rd64(L + R::L_Top);
    uint64_t base = rd64(L + R::L_Base);
    size_t nargs = top >= base ? (size_t)((top - base) / 16) : 0;
    if (nargs > 200) nargs = 200;
    size_t topOff = (size_t)(top - stack0);
    uint64_t baseCi = rd64(L + R::L_BaseCi);
    uint64_t myCi = rd64(L + R::L_Ci);
    size_t ciOff = myCi >= baseCi ? (size_t)(myCi - baseCi) : 0;
    // Push target + args above the current top, then invoke with the yieldable call helper.
    EnsureLuaStack(L, (int)nargs + 8);
    stack0 = rd64(L + R::L_Stack);
    top = stack0 + topOff;
    base = rd64(L + R::L_Base);
    *(TValue*)top = tvObj(target, TT_FUNCTION);
    for (size_t i = 0; i < nargs; ++i) {
        *(TValue*)(top + 16 + i * 16) = *(TValue*)(base + i * 16);
    }
    wr64(L + R::L_Top, top + 16 * (1 + nargs));
    ((LuaDCallInt_t)(g_exe + R::LuaDCallInt))((void*)L, (void*)top, -1, 0);
    if (rd8(L + R::L_Status) != 0) {
        // Older VM builds do not restore the yielding C frame's top to the pushed call slot;
        // record the result start so WrapContinuation can compute the result count.
        uint64_t nb = rd64(L + R::L_BaseCi);
        uint64_t startNow = rd64(L + R::L_Stack) + topOff;
        wr64(nb + ciOff + 0x10, startNow);
        return -1; // propagate yield/break marker
    }
    uint64_t ntop = rd64(L + R::L_Stack) + topOff;
    uint64_t newTop = rd64(L + R::L_Top);
    if (newTop < ntop) return 0;
    uint64_t n = (newTop - ntop) / 16;
    if (n > 1000) n = 1000;
    return (int)n;
}

int __fastcall WrapDispatch(void* Lv) {
    uint64_t L = (uint64_t)Lv;
    if (!IsActiveLuaState(L)) {
        uint64_t top = rd64(L + R::L_Top);
        *(TValue*)top = tvNil();
        wr64(L + R::L_Top, top + 16);
        return 1;
    }
    uint64_t cl = SafeCurrentClosure(L);
    uint64_t target = 0;
    {
        std::lock_guard<std::recursive_mutex> mapLock(g_closureMapMutex);
        auto it = g_wrapStates.find(cl);
        if (it != g_wrapStates.end()) target = it->second.target;
    }
    if (!target) return 0;
    return CallClosureInPlace(L, target);
}

int __fastcall NativeHookBody(void* Lv) {
    uint64_t L = (uint64_t)Lv;
    uint64_t target = SafeCurrentClosure(L);
    uint64_t hook = 0, orig = 0;
    {
        std::lock_guard<std::recursive_mutex> mapLock(g_closureMapMutex);
        auto it = g_nativeHooks.find(target);
        if (it != g_nativeHooks.end()) {
            hook = it->second.currentHook;
            orig = it->second.backupClosure;
        }
    }
    if (!hook) return 0;
    static thread_local std::vector<uint64_t> dispatchStack;
    uint64_t callCl = hook;
    bool cycle = (callCl == target);
    if (!cycle) {
        for (uint64_t active : dispatchStack) {
            if (active == callCl) { cycle = true; break; }
        }
    }
    if (cycle) callCl = orig;
    if (!callCl) return 0;
    dispatchStack.push_back(target);
    struct StackPop {
        std::vector<uint64_t>* stack;
        ~StackPop() { stack->pop_back(); }
    } pop{&dispatchStack};
    return CallClosureInPlace(L, callCl);
}

void ResetClosureState() {
    std::lock_guard<std::recursive_mutex> mapLock(g_closureMapMutex);
    {
        std::lock_guard<std::mutex> lk(g_closurePoolMutex);
        g_closurePool.clear();
        g_luaClosurePool.clear();
    }
    {
        std::lock_guard<std::mutex> lk(g_closureFnMutex);
        g_closureFns.clear();
    }
    g_wrapTargets.clear();
    g_wrapStates.clear();
    g_nativeHooks.clear();
    g_nativeHookFrames.clear();
    g_closureDebugRef.clear();
    g_hookOriginal.clear();
    g_dispatchProto = 0;
    g_root = 0;
}
