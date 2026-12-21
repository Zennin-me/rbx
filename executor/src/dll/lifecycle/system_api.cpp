#include "../vm/api.hpp"
#include "../vm/call_helpers.hpp"
#include "../crypto/crypto.hpp"
#include "../filesystem/filesystem.hpp"
#include "../logging/logging.hpp"
#include "../roblox/roblox.hpp"
#include "../scripting/script_runner.hpp"
#include "state.hpp"
#include <cstring>
#include <string>

int __fastcall fn_setclipboard(void*) {
    std::wstring w = Utf8ToWide(ArgStr(1));
    if (OpenClipboard(nullptr)) {
        EmptyClipboard();
        HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (w.size() + 1) * sizeof(wchar_t));
        if (h) {
            void* p = GlobalLock(h);
            memcpy(p, w.c_str(), (w.size() + 1) * sizeof(wchar_t));
            GlobalUnlock(h);
            SetClipboardData(CF_UNICODETEXT, h);
        }
        CloseClipboard();
    }
    return 0;
}

int __fastcall fn_isrbxactive(void*) {
    HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    if (fg) GetWindowThreadProcessId(fg, &pid);
    bool active = false;
    if (pid) {
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (h) {
            wchar_t nm[MAX_PATH];
            DWORD sz = MAX_PATH;
            if (QueryFullProcessImageNameW(h, 0, nm, &sz)) {
                std::wstring s = nm;
                if (s.find(L"RobloxPlayerBeta") != std::wstring::npos) active = true;
            }
            CloseHandle(h);
        }
    }
    LRET(tvBool(active));
}

int __fastcall fn_getthreadidentity(void*) {
    int id = 8;
    {
        std::lock_guard<std::mutex> lk(g_stateMutex);
        auto it = g_threadIdentity.find(CurL());
        if (it != g_threadIdentity.end()) id = it->second;
    }
    LRET(tvNum((double)id));
}

int __fastcall fn_setthreadidentity(void*) {
    TValue* a = Arg(1);
    int id = 8;
    if (a && a->tt == TT_NUMBER) { double d; memcpy(&d, &a->val, 8); id = (int)d; }
    // Keep the executor thread's engine identity/capabilities intact; track the
    // logical thread identity per lua_State (used by CoreGui visibility in the
    // game proxy, matching executor semantics without poisoning VM caches).
    {
        std::lock_guard<std::mutex> lk(g_stateMutex);
        g_threadIdentity[CurL()] = id;
    }
    return 0;
}

static void RawReadCaps(uint64_t L, uint64_t& capsOut, uint64_t& defOut) {
    capsOut = 0; defOut = 0;
    __try {
        uint64_t es = rd64(L + R::L_Extra);
        if (es > 0x10000) capsOut = *(volatile uint64_t*)(es + R::Extra_Capabilities);
        defOut = *(volatile uint64_t*)(g_exe + R::DefaultCapsMask);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

static void RawWriteCaps(uint64_t L, uint64_t caps, uint64_t def) {
    __try {
        uint64_t es = rd64(L + R::L_Extra);
        if (es > 0x10000) *(volatile uint64_t*)(es + R::Extra_Capabilities) = caps;
        *(volatile uint64_t*)(g_exe + R::DefaultCapsMask) = def;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

static bool InstanceClassIs(const TValue* self, const char* want) {
    if (!self || !want) return false;
    uint64_t inst = 0;
    if (!RBXVM::TryGetInstance(*self, inst) || !inst) return false;
    uint64_t cls = SafeRd64(inst + 0x18);
    if (!cls) return false;
    uint64_t nameObj = SafeRd64(cls + 0x8);
    if (!nameObj) return false;
    char buf[128];
    bool ok = false;
    __try {
        uint64_t length = *(const uint64_t*)(nameObj + 0x10);
        uint64_t capacity = *(const uint64_t*)(nameObj + 0x18);
        if (length < sizeof(buf) && length <= capacity) {
            const char* data = (capacity >= 16) ? *(const char* const*)nameObj : (const char*)nameObj;
            if (data) {
                if (length) memcpy(buf, data, (size_t)length);
                buf[length] = 0;
                ok = true;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    return ok && strcmp(buf, want) == 0;
}

// Stable mask pointer target for the internal raw_get_service closure.
static uint64_t g_serviceCallCapsMask = R::FullCapabilities;

static uint64_t* CurrentIdentityTls() {
    if (!g_exe) return nullptr;
    __try {
        void* idptr = *(void**)(g_exe + 0x8A92608);
        typedef void* (__fastcall * GetTls_t)(void*, int);
        void* p = ((GetTls_t)(g_exe + 0x8840))(idptr, 1);
        return (uint64_t*)p;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

int __fastcall fn_ns_is_avatar_editor(void*) {
    TValue* self = Arg(1);
    LRET(tvBool(InstanceClassIs(self, "AvatarEditorService")));
}

// Temporarily raise the calling thread's capabilities (and its identity TLS
// engine-capability cache) while the internal GetService helper resolves
// restricted services. Returns the previous values as exact 32-bit chunks so
// the Lua wrapper can restore them after the call, including across yields.
int __fastcall fn_ns_service_caps_push(void*) {
    uint64_t L = CurL();
    uint64_t oldCaps = 0;
    __try {
        uint64_t es = rd64(L + R::L_Extra);
        if (es > 0x10000) {
            oldCaps = *(volatile uint64_t*)(es + R::Extra_Capabilities);
            *(volatile uint64_t*)(es + R::Extra_Capabilities) = R::FullCapabilities;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    uint64_t tlsPtr = (uint64_t)CurrentIdentityTls();
    uint64_t oldEng = 0;
    if (tlsPtr) {
        __try {
            oldEng = rd64(tlsPtr + 0x28);
            wr64(tlsPtr + 0x28, R::FullCapabilities);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            tlsPtr = 0;
        }
    }
    PushTV(tvNum((double)(oldCaps >> 32)));
    PushTV(tvNum((double)(oldCaps & 0xFFFFFFFFULL)));
    PushTV(tvNum((double)tlsPtr));
    PushTV(tvNum((double)(oldEng >> 32)));
    PushTV(tvNum((double)(oldEng & 0xFFFFFFFFULL)));
    return 5;
}

int __fastcall fn_ns_service_caps_pop(void*) {
    double capHi = 0, capLo = 0, tlsD = 0, engHi = 0, engLo = 0;
    TValue* a = Arg(1);
    TValue* b = Arg(2);
    TValue* c = Arg(3);
    TValue* d = Arg(4);
    TValue* e = Arg(5);
    if (a && a->tt == TT_NUMBER) memcpy(&capHi, &a->val, 8);
    if (b && b->tt == TT_NUMBER) memcpy(&capLo, &b->val, 8);
    if (c && c->tt == TT_NUMBER) memcpy(&tlsD, &c->val, 8);
    if (d && d->tt == TT_NUMBER) memcpy(&engHi, &d->val, 8);
    if (e && e->tt == TT_NUMBER) memcpy(&engLo, &e->val, 8);
    uint64_t oldCaps = ((uint64_t)capHi << 32) | ((uint64_t)capLo & 0xFFFFFFFFULL);
    uint64_t tlsPtr = (uint64_t)tlsD;
    uint64_t oldEng = ((uint64_t)engHi << 32) | ((uint64_t)engLo & 0xFFFFFFFFULL);
    uint64_t L = CurL();
    if (oldCaps) {
        __try {
            uint64_t es = rd64(L + R::L_Extra);
            if (es > 0x10000) *(volatile uint64_t*)(es + R::Extra_Capabilities) = oldCaps;
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    if (tlsPtr > 0x10000) {
        __try { wr64(tlsPtr + 0x28, oldEng); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    LRET(tvNil());
}

int __fastcall fn_ns_get_service(void*) {
    TValue* inst = Arg(1);
    if (!inst || inst->tt != TT_USERDATA) LRET(tvNil());
    std::string name = ArgStr(2);
    if (name.empty()) LRET(tvNil());
    uint64_t L = CurL();
    uint64_t oldCaps = 0, oldDefault = 0;
    RawReadCaps(L, oldCaps, oldDefault);
    RawWriteCaps(L, R::FullCapabilities, R::FullCapabilities);
    TValue out = tvNil();
    {
        std::vector<TValue> rr;
        if (CallHelper("safe_get_service", { *inst, MakeString(name) }, rr) && !rr.empty())
            out = rr[0];
    }
    RawWriteCaps(L, oldCaps, oldDefault);
    PushTV(out);
    return 1;
}

namespace {
uint64_t g_origInstanceIndexFn = 0;
uint64_t g_origInstanceNamecallFn = 0;
uint64_t g_patchedIndexClosure = 0;
uint64_t g_patchedNamecallClosure = 0;
uint64_t g_gameNamecallHook = 0;
uint64_t g_gameIndexHook = 0;
TValue g_httpGetClosure{};
TValue g_httpPostClosure{};
TValue g_gameUserdata{};
TValue g_getServiceMethodClosure{};

bool IsGameArg(const TValue* tv) {
    if (!tv || tv->tt != TT_USERDATA) return false;
    if (g_gameUserdata.tt == TT_USERDATA && g_gameUserdata.val == tv->val) return true;
    uint64_t gi = RBXVM::GetGameInstance();
    uint64_t inst = 0;
    if (gi && RBXVM::TryGetInstance(*tv, inst) && inst == gi) return true;
    return false;
}

uint64_t FindHelperClosure(const char* name) {
    return FindHelper(name ? name : "");
}

int CallHelperWithResults(uint64_t helper, const std::vector<TValue>& args, std::vector<TValue>& out) {
    out.clear();
    if (!helper) return 0;
    CallClosure(helper, args, -1, out, nullptr, true);
    return (int)out.size();
}

int PerformNamecallNoHook(void* Lv, const std::string& method, uint64_t atom) {
    uint64_t L = (uint64_t)Lv;
    TValue* self = Arg(1);
    if (!method.empty() && IsGameArg(self)) {
        if (method == "HttpGet" || method == "HttpGetAsync") {
            return fn_ns_http_get(nullptr);
        }
        if (method == "HttpPost" || method == "HttpPostAsync") {
            return fn_ns_http_post(nullptr);
        }
        if (method == "GetService") {
            TValue* a2 = Arg(2);
            if (a2 && a2->tt == TT_STRING && ReadTString(a2->val) == "CoreGui") {
                int id = 8;
                {
                    std::lock_guard<std::mutex> lk(g_stateMutex);
                    auto it = g_threadIdentity.find(CurL());
                    if (it != g_threadIdentity.end()) id = it->second;
                }
                if (id < 6) {
                    PushTV(tvNil());
                    return 1;
                }
                uint64_t before = LTop();
                int n = fn_ns_get_service(nullptr);
                uint64_t after = LTop();
                if (n > 0 && after >= before + 16) {
                    TValue rv = *(TValue*)(after - 16);
                    if (rv.tt == TT_USERDATA) return n;
                    wr64(L + R::L_Top, after - 16);
                }
                if (after >= before + 16 && LTop() == before + 16) wr64(L + R::L_Top, before);
                wr64(L + 0x68, atom);
            }
        }
    }
    if (method == "BindToRenderStep" || method == "UnbindFromRenderStep") {
        uint64_t hh = FindHelperClosure("renderstep_track");
        if (hh) {
            int n = NArgs();
            std::vector<TValue> args;
            args.reserve((size_t)n + 1);
            args.push_back(MakeString(method));
            for (int i = 2; i <= n; ++i) {
                TValue* a = Arg(i);
                args.push_back(a ? *a : tvNil());
            }
            std::vector<TValue> rr;
            CallHelperWithResults(hh, args, rr);
            wr64(L + 0x68, atom);
        }
    }
    if (!g_origInstanceNamecallFn) return RaiseLuaError("instance namecall unavailable");
    typedef int (__fastcall *MetaFn)(void*);
    return ((MetaFn)g_origInstanceNamecallFn)(Lv);
}
} // namespace

static thread_local bool g_indexBypassOnce = false;
int __fastcall fn_ns_arm_index_bypass(void*) {
    g_indexBypassOnce = true;
    LRET(tvNil());
}

int __fastcall fn_ns_instance_index(void* Lv) {
    TValue* self = Arg(1);
    TValue* key = Arg(2);
    (void)Lv;
    bool skipHook = g_indexBypassOnce;
    g_indexBypassOnce = false;
    std::string ks;
    bool keyIsString = key && key->tt == TT_STRING;
    if (keyIsString) ks = ReadTString(key->val);
    if (keyIsString && ks == "PromptAllowInventoryReadAccess" && InstanceClassIs(self, "AvatarEditorService")) {
        return RaiseLuaError("The current thread cannot call 'PromptAllowInventoryReadAccess' (lacking capability AssetRead)");
    }
    if (!skipHook && g_gameIndexHook > 0x10000) {
        uint64_t hh = FindHelperClosure("run_game_index_hook");
        if (hh) {
            std::vector<TValue> args = { tvObj(g_gameIndexHook, TT_FUNCTION), self ? *self : tvNil(), key ? *key : tvNil() };
            std::vector<TValue> rr;
            CallHelperWithResults(hh, args, rr);
            for (auto& tv : rr) PushTV(tv);
            return (int)rr.size();
        }
    }
    if (keyIsString && IsGameArg(self)) {
        if (ks == "GetService") {
            PushTV(g_getServiceMethodClosure);
            return 1;
        }
        if (ks == "HttpGet" || ks == "HttpGetAsync") {
            PushTV(g_httpGetClosure);
            return 1;
        }
        if (ks == "HttpPost" || ks == "HttpPostAsync") {
            PushTV(g_httpPostClosure);
            return 1;
        }
    }
    if (!g_origInstanceIndexFn) return RaiseLuaError("instance index unavailable");
    typedef int (__fastcall *MetaFn)(void*);
    return ((MetaFn)g_origInstanceIndexFn)(Lv);
}

int __fastcall fn_ns_instance_namecall(void* Lv) {
    uint64_t L = (uint64_t)Lv;
    uint64_t atom = rd64(L + 0x68);
    std::string method;
    if (atom > 0x10000) method = ReadTString(atom);
    if (g_gameNamecallHook > 0x10000) {
        uint64_t hh = FindHelperClosure("run_game_namecall_hook");
        if (hh) {
            int n = NArgs();
            std::vector<TValue> args;
            args.reserve((size_t)n + 2);
            args.push_back(tvObj(g_gameNamecallHook, TT_FUNCTION));
            args.push_back(MakeString(method));
            for (int i = 1; i <= n; ++i) {
                TValue* a = Arg(i);
                args.push_back(a ? *a : tvNil());
            }
            std::vector<TValue> rr;
            CallHelperWithResults(hh, args, rr);
            wr64(L + 0x68, atom);
            for (auto& tv : rr) PushTV(tv);
            return (int)rr.size();
        }
    }
    return PerformNamecallNoHook(Lv, method, atom);
}

int __fastcall fn_ns_instance_index_original(void* Lv) {
    if (!g_origInstanceIndexFn) return RaiseLuaError("instance index unavailable");
    typedef int (__fastcall *MetaFn)(void*);
    return ((MetaFn)g_origInstanceIndexFn)(Lv);
}

int __fastcall fn_ns_instance_namecall_original(void* Lv) {
    uint64_t L = (uint64_t)Lv;
    int n = NArgs();
    TValue* meth = Arg(1);
    if (!meth || meth->tt != TT_STRING) return RaiseLuaError("namecall method expected");
    std::string method = ReadTString(meth->val);
    uint64_t atom = meth->val;
    uint64_t base = LBase();
    uint64_t top = LTop();
    for (int i = 2; i <= n; ++i) {
        TValue* src = (TValue*)(base + (uint64_t)(i - 1) * 16);
        TValue* dst = (TValue*)(base + (uint64_t)(i - 2) * 16);
        *dst = *src;
    }
    wr64(L + R::L_Top, top >= 16 ? top - 16 : base);
    wr64(L + 0x68, atom);
    return PerformNamecallNoHook(Lv, method, atom);
}

int __fastcall fn_ns_set_game_namecall_hook(void*) {
    TValue* a = Arg(1);
    uint64_t prev = g_gameNamecallHook;
    if (!a || a->tt == TT_NIL) {
        g_gameNamecallHook = 0;
        logf("set namecall hook nil prev=%llX", (unsigned long long)prev);
        LRET(tvNil());
    }
    if (a->tt != TT_FUNCTION) LRET(tvNil());
    g_gameNamecallHook = a->val;
    logf("set namecall hook fn=%llX prev=%llX", (unsigned long long)g_gameNamecallHook, (unsigned long long)prev);
    if (prev > 0x10000) LRET(tvObj(prev, TT_FUNCTION));
    LRET(tvNil());
}

int __fastcall fn_ns_set_namecall_method(void*) {
    TValue* a = Arg(1);
    uint64_t L = CurL();
    if (L > 0x10000) {
        if (!a || a->tt == TT_NIL) wr64(L + 0x68, 0);
        else if (a->tt == TT_STRING) wr64(L + 0x68, a->val);
    }
    LRET(tvNil());
}

int __fastcall fn_ns_set_game_index_hook(void*) {
    TValue* a = Arg(1);
    uint64_t prev = g_gameIndexHook;
    if (!a || a->tt == TT_NIL) {
        g_gameIndexHook = 0;
        LRET(tvNil());
    }
    if (a->tt != TT_FUNCTION) LRET(tvNil());
    g_gameIndexHook = a->val;
    if (prev > 0x10000) LRET(tvObj(prev, TT_FUNCTION));
    LRET(tvNil());
}

// Trampoline installed in the shared Instance metatable's __index/__namecall
// C closures. Keeps the metatable table untouched (real Instance identity,
// equality, metamethod caches and method fingerprints stay native).
static uint64_t ReadCurrentClosureSafe(uint64_t L) {
    uint64_t cl = 0;
    __try {
        uint64_t ci = rd64(L + R::L_Ci);
        uint64_t fslot = ci > 0x10000 ? rd64(ci + R::Ci_Func) : 0;
        if (fslot > 0x10000) {
            TValue fv = *(TValue*)fslot;
            if (fv.tt == TT_FUNCTION) cl = fv.val;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        cl = 0;
    }
    return cl;
}

int __fastcall InstanceMetaTrampoline(void* Lv) {
    uint64_t L = (uint64_t)Lv;
    ApiCallGuard apiGuard(L);
    if (!apiGuard.ok) {
        if (g_origInstanceIndexFn) {
            typedef int (__fastcall *MetaFn)(void*);
            return ((MetaFn)g_origInstanceIndexFn)(Lv);
        }
        return 0;
    }
    uint64_t cl = ReadCurrentClosureSafe(L);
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
    int r = 0;
    if (cl && cl == g_patchedIndexClosure) {
        r = fn_ns_instance_index(Lv);
    } else if (cl && cl == g_patchedNamecallClosure) {
        r = fn_ns_instance_namecall(Lv);
    } else if (g_origInstanceIndexFn) {
        typedef int (__fastcall *MetaFn)(void*);
        r = ((MetaFn)g_origInstanceIndexFn)(Lv);
    }
    return r;
}

void ResetInstanceHooks() {
    g_gameNamecallHook = 0;
    g_gameIndexHook = 0;
    g_httpGetClosure = tvNil();
    g_httpPostClosure = tvNil();
    g_gameUserdata = tvNil();
    g_getServiceMethodClosure = tvNil();
    g_patchedIndexClosure = 0;
    g_patchedNamecallClosure = 0;
}

static bool SafeWriteTV(uint64_t addr, TValue tv) {
    __try {
        *(TValue*)addr = tv;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool InstallInstanceHooks() {
    ResetInstanceHooks();
    // Instance metatable dispatch is routed through Lua wrappers installed in
    // the VM's cached metamethod slots. Lua closures keep hook calls yieldable
    // (WaitForChild etc.), while the metatable table itself stays untouched so
    // FlowVM/Luraph anti-tamper fingerprints still see native closures.
    uint64_t wName = FindHelperClosure("instance_namecall_wrapper");
    if (!wName) {
        logf("instance hooks: lua namecall wrapper missing");
        return false;
    }
    TValue gameTv{};
    if (!RBXVM::TryGetGame(gameTv) || gameTv.tt != TT_USERDATA) {
        logf("instance hooks: game Instance unavailable");
        return false;
    }
    g_gameUserdata = gameTv;
    uint64_t mt = 0;
    if (!RBXVM::GetMetatablePtr(gameTv, mt) || mt < 0x10000) {
        logf("instance hooks: Instance metatable unavailable");
        return false;
    }
    TValue mtTv = tvObj(mt, TT_TABLE);
    std::vector<TValue> rr;
    if (!CallHelper("rawget_key", { mtTv, MakeString("__index") }, rr) || rr.empty() || rr[0].tt != TT_FUNCTION) {
        logf("instance hooks: __index missing");
        return false;
    }
    TValue mtIndex = rr[0];
    // __index keeps the native closure identity (Myriad checks debug.info on
    // the Instance metatable's __index closure); patch its C entry in place.
    if (rd8(mtIndex.val + R::Closure_IsC) == 0) {
        logf("instance hooks: unexpected __index layout");
        return false;
    }
    uint64_t curIndexCfn = rd64(mtIndex.val + R::Closure_CFn);
    if (curIndexCfn != (uint64_t)&InstanceMetaTrampoline) g_origInstanceIndexFn = curIndexCfn;
    if (!g_origInstanceIndexFn) {
        logf("instance hooks: original __index C entry unavailable");
        return false;
    }
    g_patchedIndexClosure = mtIndex.val;
    RootLuaValue(mtIndex);
    wr64(mtIndex.val + R::Closure_CFn, (uint64_t)&InstanceMetaTrampoline);
    TValue httpGet = tvNil(), httpPost = tvNil();
    if (!CallHelper("rawget_key", { tvObj(g_lua.env, TT_TABLE), MakeString("ns_http_get") }, rr) || rr.empty()) {
        logf("instance hooks: ns_http_get missing");
        return false;
    }
    httpGet = rr[0];
    if (!CallHelper("rawget_key", { tvObj(g_lua.env, TT_TABLE), MakeString("ns_http_post") }, rr) || rr.empty()) {
        logf("instance hooks: ns_http_post missing");
        return false;
    }
    httpPost = rr[0];
    g_httpGetClosure = httpGet;
    g_httpPostClosure = httpPost;
    uint64_t svcMethodCl = FindHelperClosure("get_service_method");
    if (!svcMethodCl) {
        logf("instance hooks: get_service_method helper missing");
        return false;
    }
    g_getServiceMethodClosure = tvObj(svcMethodCl, TT_FUNCTION);
    if (!RootLuaValue(g_getServiceMethodClosure)) {
        logf("instance hooks: get_service_method root failed");
        return false;
    }
    uint64_t rawSvcCl = FindHelperClosure("raw_get_service");
    if (!rawSvcCl) {
        logf("instance hooks: raw_get_service helper missing");
        return false;
    }
    uint64_t rawSvcProto = rd64(rawSvcCl + R::Closure_Proto);
    if (rawSvcProto > 0x10000) {
        // Proto capabilities are VM2-encoded pointers to a capability mask.
        // This internal helper resolves trusted services with full capabilities;
        // its caller restores the thread mask immediately afterwards.
        uint64_t field = rawSvcProto + 0x70;
        wr64(field, field - (uint64_t)&g_serviceCallCapsMask);
    }
    uint64_t arr = SafeRd64(mt + 0x28);
    if (arr < 0x10000) {
        logf("instance hooks: Instance cache array unavailable");
        return false;
    }
    TValue nameTv = tvObj(wName, TT_FUNCTION);
    if (!RootLuaValue(nameTv)) {
        logf("instance hooks: namecall wrapper root failed");
        return false;
    }
    // Hidden cache slot immediately preceding the metatable's array part:
    // arr[-4] is the cached __namecall closure used by the VM fast path.
    if (!SafeWriteTV(arr - 0x40, nameTv)) {
        logf("instance hooks: cache slot patch exception");
        return false;
    }
    if (!g_origInstanceIndexFn) {
        logf("instance hooks: C index pointer unavailable");
        ResetInstanceHooks();
        return false;
    }
    logf("instance hooks installed (namecall=%llX index=%llX/%llX)", (unsigned long long)wName,
         (unsigned long long)mtIndex.val, (unsigned long long)g_origInstanceIndexFn);
    return true;
}

int __fastcall fn_ns_clean_getgenv(void*) {
    uint64_t env = g_lua.runtimeEnv > 0x10000 ? g_lua.runtimeEnv : g_lua.env;
    LRET(tvObj(env, TT_TABLE));
}

int __fastcall fn_ns_set_clean_env(void*) {
    TValue* a = Arg(1);
    if (a && a->tt == TT_TABLE && a->val > 0x10000) {
        g_lua.runtimeEnv = a->val;
        LRET(tvBool(true));
    }
    LRET(tvBool(false));
}

// Stable per-device identifier for FlowAuth/Luraph/Luarmor HWID checks. Uses
// Windows' MachineGuid when available, then volume/computer identity, hashed
// so raw system identifiers never leave the process.
std::string GetExecutorHwid() {
    static std::mutex hwidMutex;
    static std::string cached;
    std::lock_guard<std::mutex> lk(hwidMutex);
    if (!cached.empty()) return cached;
    std::string material;
    wchar_t guid[128] = {0};
    DWORD sz = sizeof(guid);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Cryptography", L"MachineGuid",
                     RRF_RT_REG_SZ, nullptr, guid, &sz) == ERROR_SUCCESS && guid[0]) {
        material = WideToUtf8(guid);
    }
    if (material.empty()) {
        wchar_t sys[MAX_PATH] = {0};
        if (GetSystemWindowsDirectoryW(sys, MAX_PATH)) {
            DWORD serial = 0;
            if (GetVolumeInformationW(sys, nullptr, 0, &serial, nullptr, nullptr, nullptr, 0)) {
                material = "vol:" + std::to_string(serial);
            }
        }
    }
    wchar_t cname[MAX_COMPUTERNAME_LENGTH + 1] = {0};
    DWORD csz = MAX_COMPUTERNAME_LENGTH + 1;
    if (GetComputerNameW(cname, &csz)) {
        if (!material.empty()) material += "|";
        material += WideToUtf8(cname);
    }
    if (material.empty()) material = "bewst-fallback-device";
    std::string hex;
    if (!ComputeHash("sha256", material, hex) || hex.empty()) {
        // Deterministic fallback if the crypto provider is unavailable.
        uint64_t h = 1469598103934665603ULL;
        for (unsigned char c : material) { h ^= c; h *= 1099511628211ULL; }
        char buf[32];
        snprintf(buf, sizeof(buf), "%016llX%016llX", (unsigned long long)h, (unsigned long long)~h);
        hex = buf;
    }
    cached = hex;
    return cached;
}

// Stable per-user identifier derived from the device HWID (distinct value,
// mirrors Syn-User-Identifier semantics without exposing raw identifiers).
std::string GetExecutorUserId() {
    static std::mutex uidMutex;
    static std::string cached;
    std::lock_guard<std::mutex> lk(uidMutex);
    if (!cached.empty()) return cached;
    std::string hex;
    if (!ComputeHash("sha256", "bewst-user|" + GetExecutorHwid(), hex) || hex.empty()) {
        hex = GetExecutorHwid();
    }
    cached = hex;
    return cached;
}

int __fastcall fn_gethwid(void*) {
    PushString(GetExecutorHwid());
    return 1;
}

int __fastcall fn_ns_elevate_thread(void*) {
    ElevateThreadCaps(CurL(), true);
    return 0;
}

int __fastcall fn_getfpscap(void*) {
    LRET(tvNum((double)g_fpsCap));
}

int __fastcall fn_clearteleportqueue(void*) {
    ClearTeleportQueue();
    return 0;
}

int __fastcall fn_setfpscap(void*) {
    TValue* a = Arg(1);
    if (a && a->tt == TT_NUMBER) { double d; memcpy(&d, &a->val, 8); g_fpsCap = (int)d; }
    return 0;
}

int __fastcall fn_getrawmetatable(void*) {
    TValue* a = Arg(1);
    if (!a) LRET(tvNil());
    uint64_t mt = 0;
    if (a->tt == TT_TABLE) {
        if (a->val > 0x10000) mt = rd64(a->val + R::Table_Metatable);
    } else if (a->tt == TT_USERDATA) {
        if (!RBXVM::GetMetatablePtr(*a, mt)) mt = 0;
    } else {
        uint64_t L = CurL();
        uint64_t g = L > 0x10000 ? rd64(L + 0x20) : 0;
        if (g > 0x10000 && a->tt >= 0 && a->tt < 14)
            mt = rd64(g + 0x338 + (uint64_t)a->tt * 8);
    }
    if (mt < 0x10000) LRET(tvNil());
    LRET(tvObj(mt, TT_TABLE));
}

int __fastcall fn_hookmetamethod(void*) {
    TValue* obj = Arg(1);
    TValue* hook = Arg(3);
    if (!obj || !hook || hook->tt != TT_FUNCTION) LRET(tvNil());
    std::string method = ArgStr(2);
    uint64_t mt = 0;
    if (obj->tt == TT_TABLE) {
        if (obj->val > 0x10000) mt = rd64(obj->val + R::Table_Metatable);
    } else if (obj->tt == TT_USERDATA) {
        if (!RBXVM::GetMetatablePtr(*obj, mt)) mt = 0;
    } else {
        LRET(tvNil());
    }
    if (mt < 0x10000) LRET(tvNil());
    uint64_t inst = 0;
    if (RBXVM::TryGetInstance(*obj, inst)) {
        // Never rawset into the shared Instance metatable: Roblox's userdata
        // fast path depends on its layout/readonly state, and mutating it
        // causes core scripts (notably CameraModule) to fail.
        size_t mark = TopOff();
        PushString(method);
        TValue key = *(TValue*)(LTop() - 16);
        TValue mtTv = tvObj(mt, TT_TABLE);
        std::vector<TValue> rr;
        TValue original = tvNil();
        if (CallHelper("rawget_key", { mtTv, key }, rr) && !rr.empty()) original = rr[0];
        RestoreTopOff(mark);
        PushTV(original);
        return 1;
    }
    size_t mark = TopOff();
    PushString(method);
    TValue key = *(TValue*)(LTop() - 16);
    TValue mtTv = tvObj(mt, TT_TABLE);
    std::vector<TValue> rr;
    TValue original = tvNil();
    if (CallHelper("rawget_key", { mtTv, key }, rr) && !rr.empty()) original = rr[0];
    RestoreTopOff(mark);
    if (original.tt == TT_FUNCTION) {
        uint64_t backup = 0;
        if (HookClosureInternal(original.val, hook->val, backup)) {
            LRET(tvObj(backup, TT_FUNCTION));
        }
        LRET(original);
    }
    // No existing function: install the hook directly in the metatable.
    std::vector<TValue> hs;
    CallHelper("rawset_key", { mtTv, key, *hook }, hs);
    LRET(original);
}

int __fastcall fn_setrawmetatable(void*) {
    TValue* a = Arg(1);
    TValue* b = Arg(2);
    if (!a) LRET(tvBool(false));
    uint64_t mt = (b && b->tt == TT_TABLE) ? b->val : 0;
    if (a->tt == TT_TABLE) {
        if (a->val < 0x10000) LRET(tvBool(false));
        wr64(a->val + R::Table_Metatable, mt);
        LRET(*a);
    }
    if (a->tt == TT_USERDATA) {
        LRET(tvBool(false));
    }
    uint64_t L = CurL();
    uint64_t g = L > 0x10000 ? rd64(L + 0x20) : 0;
    if (g < 0x10000 || a->tt < 0 || a->tt >= 14) LRET(tvBool(false));
    wr64(g + 0x338 + (uint64_t)a->tt * 8, mt);
    LRET(tvBool(true));
}

int __fastcall fn_isreadonly(void*) {
    TValue* a = Arg(1);
    if (!a || a->tt != TT_TABLE) LRET(tvBool(false));
    LRET(tvBool((rd8(a->val + R::Table_Readonly) & 1) != 0));
}

int __fastcall fn_setreadonly(void*) {
    TValue* a = Arg(1);
    TValue* b = Arg(2);
    if (!a || a->tt != TT_TABLE) return 0;
    // Booleans store their value in the low 32 bits (upper bits can be stale).
    bool ro = true;
    if (b && b->tt == TT_BOOL) ro = (uint32_t)b->val != 0;
    else if (b && b->tt == TT_NIL) ro = true;
    uint8_t v = rd8(a->val + R::Table_Readonly);
    wr8(a->val + R::Table_Readonly, ro ? (uint8_t)(v | 1) : (uint8_t)(v & ~1));
    return 0;
}

int __fastcall fn_getnamecallmethod(void*) {
    uint64_t ts = rd64(CurL() + 0x68);
    if (ts < 0x10000) LRET(tvNil());
    PushString(ReadTString(ts));
    return 1;
}
static bool RawFireTouchCall(void* ws, void* a, void* b, uint8_t flag, bool begin) {
    using FireTouch_t = void(__fastcall*)(void*, void*, void*, uint8_t, bool);
    __try {
        ((FireTouch_t)(g_exe + R::FireTouchInterest))(ws, a, b, flag, begin);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int __fastcall fn_firetouchinterest(void*) {
    TValue* a = Arg(1);
    TValue* b = Arg(2);
    TValue* t = Arg(3);
    uint64_t ia = 0, ib = 0;
    if (!a || !b || !RBXVM::TryGetInstance(*a, ia) || !RBXVM::TryGetInstance(*b, ib))
        return RaiseLuaError("expected Instance");
    bool toggle = t && t->tt == TT_BOOL && (uint32_t)t->val != 0;
    uint64_t pa = 0, pb = 0, world = 0;
    __try {
        pa = rd64(ia + 0x178);
        pb = rd64(ib + 0x178);
        if (pa) world = rd64(pa + 0x200);
    } __except (EXCEPTION_EXECUTE_HANDLER) { pa = pb = world = 0; }
    if (!world || !pa || !pb) return RaiseLuaError("instance has no world root");
    // flag 0 dispatches Touched, flag 1 dispatches TouchEnded.
    if (!RawFireTouchCall((void*)world, (void*)pa, (void*)pb, toggle ? 1 : 0, !toggle))
        return RaiseLuaError("firetouchinterest failed");
    return 0;
}

int __fastcall fn_fireclickdetector(void*) { return 0; }
int __fastcall fn_messagebox(void*) { return 0; }

int __fastcall fn_rconsoleprint(void*) {
    logf("[rconsole] %s", ArgStr(1).c_str());
    return 0;
}

int __fastcall fn_rconsolesettitle(void*) {
    g_consoleTitle = ArgStr(1);
    return 0;
}

int __fastcall fn_rconsoleinput(void*) { PushString(""); return 1; }

int __fastcall fn_queue_on_teleport(void*) {
    std::string s = ArgStr(1);
    if (!s.empty()) QueueTeleportScript(s);
    return 0;
}

int __fastcall fn_getcustomasset(void*) {
    std::filesystem::path p;
    std::string in = ArgStr(1);
    if (!ResolvePath(in, p)) { PushTV(tvNil()); PushString("invalid path"); return 2; }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(p, ec)) { PushTV(tvNil()); PushString("file not found"); return 2; }
    std::string rel = p.lexically_relative(WorkspaceDir()).generic_string();
    PushString("rbxasset://" + rel);
    return 1;
}

int __fastcall fn_gethui(void*) {
    std::vector<TValue> r;
    if (CallHelper("gethui_impl", {}, r) && !r.empty() && r[0].tt != TT_NIL) LRET(r[0]);
    LRET(tvNil());
}

