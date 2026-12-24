#include "../vm/api.hpp"
#include "../vm/closures.hpp"
#include "../vm/call_helpers.hpp"
#include "../crypto/crypto.hpp"
#include "../filesystem/filesystem.hpp"
#include "../logging/logging.hpp"
#include "../roblox/roblox.hpp"
#include "../scripting/script_runner.hpp"
#include "state.hpp"
#include <Windows.h>
#include <commdlg.h>
#include <shlobj.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
#include <string>
#include <vector>
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "windowscodecs.lib")

static bool ReadNumberArg(int idx, double& out) {
    TValue* a = Arg(idx);
    if (!a || a->tt != TT_NUMBER) return false;
    memcpy(&out, &a->val, 8);
    return true;
}

static bool SafeReadU32(uint64_t addr, uint32_t& out) {
    out = 0;
    if (addr < 0x10000) return false;
    __try { out = *(volatile uint32_t*)addr; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

static bool SafeReadU64(uint64_t addr, uint64_t& out) {
    out = 0;
    if (addr < 0x10000) return false;
    __try { out = *(volatile uint64_t*)addr; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

static bool SafeWriteU64(uint64_t addr, uint64_t val) {
    if (addr < 0x10000) return false;
    __try { *(volatile uint64_t*)addr = val; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

static bool SafeWriteU8(uint64_t addr, uint8_t val) {
    if (addr < 0x10000) return false;
    __try { *(volatile uint8_t*)addr = val; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

static uint64_t CapsForIdentity(int id) {
    int v = id;
    uint64_t caps = 0;
    if (g_exe) {
        typedef uint64_t(__fastcall* GetCaps_t)(const int*);
        __try { caps = ((GetCaps_t)(g_exe + R::GetCapabilities))(&v); }
        __except (EXCEPTION_EXECUTE_HANDLER) { caps = 0; }
    }
    if (!caps && id >= 8) caps = R::FullCapabilities;
    return caps;
}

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

static uint64_t* CurrentIdentityTls();

static void RawSetThreadIdentityFields(uint64_t L, int id, uint64_t caps) {
    if (L > 0x10000) {
        uint64_t es = SafeRd64(L + R::L_Extra);
        if (es > 0x10000) {
            __try {
                *(volatile uint32_t*)(es + R::Extra_Identity) = (uint32_t)id;
                *(volatile uint64_t*)(es + R::Extra_Capabilities) = caps;
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
    }
    uint64_t* tls = CurrentIdentityTls();
    if (tls) {
        __try {
            *(volatile uint64_t*)(tls + 0) = (uint64_t)(uint32_t)id;
            *(volatile uint64_t*)((uint64_t)tls + 0x20) = caps;
            *(volatile uint64_t*)((uint64_t)tls + 0x28) = caps;
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
}

int __fastcall fn_getthreadidentity(void*) {
    uint64_t L = CurL();
    int id = 8;
    bool have = false;
    {
        std::lock_guard<std::mutex> lk(g_stateMutex);
        auto it = g_threadIdentity.find(L);
        if (it != g_threadIdentity.end()) { id = it->second; have = true; }
    }
    if (!have && L > 0x10000) {
        uint64_t es = SafeRd64(L + R::L_Extra);
        uint32_t v = 0;
        if (es > 0x10000 && SafeReadU32(es + R::Extra_Identity, v) && v <= 1000000u)
            id = (int)v;
    }
    LRET(tvNum((double)id));
}

int __fastcall fn_setthreadidentity(void*) {
    double d = 8;
    if (ReadNumberArg(1, d)) {
        if (d != d) d = 8;
        else if (d < 0) d = 0;
        else if (d > 1000000) d = 1000000;
    }
    int id = (int)d;
    uint64_t L = CurL();
    {
        std::lock_guard<std::mutex> lk(g_stateMutex);
        g_threadIdentity[L] = id;
    }
    uint64_t caps = (id >= 7) ? 0xFFFFFFFFFFFFFFFFULL : (0xFFFFFFFFFFFFFF00ULL | CapsForIdentity(id));
    RawSetThreadIdentityFields(L, id, caps);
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
static uint64_t g_serviceCallCapsMask = 0xFFFFFFFFFFFFFFFFULL;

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

static bool ClassNameMatches(uint64_t obj, const char* want) {
    bool match = false;
    __try {
        uint64_t desc = rd64(obj + 0x18);
        if (desc >= 0x10000) {
            uint64_t namePtr = rd64(desc + 0x8);
            if (namePtr >= 0x10000) {
                const char* s = (const char*)namePtr;
                size_t i = 0;
                while (want[i] && s[i] == want[i]) ++i;
                match = (want[i] == '\0' && s[i] == '\0');
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        match = false;
    }
    return match;
}

static bool ReadChildRange(uint64_t dm, uint64_t& a, uint64_t& b) {
    bool ok = false;
    a = b = 0;
    __try {
        uint64_t cptr = rd64(dm + R::ChildrenOff);
        if (cptr >= 0x10000) {
            a = rd64(cptr);
            b = rd64(cptr + 8);
            ok = (a >= 0x10000 && b > a && b - a <= 0x20000);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    return ok;
}

static bool PushInstanceFromPairNoThrow(const void* sharedPtrAddr) {
    bool ok = false;
    __try {
        ok = EnsureLuaStack(CurL(), 4) && RBXVM::PushInstanceFromSharedPtr(sharedPtrAddr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    return ok;
}

int __fastcall fn_ns_find_coregui(void*) {
    uint64_t dm = g_lua.dm;
    if (dm < 0x10000) LRET(tvNil());
    uint64_t a = 0, b = 0;
    if (!ReadChildRange(dm, a, b)) LRET(tvNil());
    for (uint64_t p = a; p + 16 <= b; p += 16) {
        uint64_t obj = rd64(p);
        if (obj < 0x10000) continue;
        if (!ClassNameMatches(obj, "CoreGui")) continue;
        if (PushInstanceFromPairNoThrow((const void*)p)) return 1;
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
uint64_t g_instanceDirectAccessAddr = 0;
uint64_t g_savedDirectIndex = 0;
uint64_t g_savedDirectNewindex = 0;
uint64_t g_savedDirectNamecall = 0;
TValue g_httpGetClosure{};
TValue g_httpPostClosure{};
TValue g_gameUserdata{};
TValue g_getServiceMethodClosure{};

struct ReadonlySavedState {
    uint8_t flags = 0;
    uint8_t tmcache = 0;
    uint64_t array = 0;
};
static std::mutex g_roStateMutex;
static std::unordered_map<uint64_t, ReadonlySavedState> g_roSavedStates;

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
    // HttpService:GetUserAgent is RobloxScript-gated; expose it to executor
    // scripts without granting the broad RobloxScript capability bit.
    if (method == "GetUserAgent") {
        TValue* self = Arg(1);
        if (self && InstanceClassIs(self, "HttpService")) {
            PushString("Roblox/WinInet");
            return 1;
        }
    }
    if (method == "SetItem" || method == "GetItem" || method == "HasItem" || method == "RemoveItem" ||
        method == "SetTutorialState" || method == "GetTutorialState") {
        TValue* self = Arg(1);
        const char* helperName = nullptr;
        if (self && InstanceClassIs(self, "MemStorageService")) {
            helperName = method == "SetItem" ? "mem_set_item" :
                         method == "GetItem" ? "mem_get_item" :
                         method == "HasItem" ? "mem_has_item" :
                         method == "RemoveItem" ? "mem_remove_item" : nullptr;
        } else if (self && InstanceClassIs(self, "UserGameSettings")) {
            helperName = method == "SetTutorialState" ? "tutorial_set" :
                         method == "GetTutorialState" ? "tutorial_get" : nullptr;
        }
        if (helperName) {
            uint64_t h = FindHelperClosure(helperName);
            if (h) {
                int n = NArgs();
                std::vector<TValue> args;
                for (int i = 1; i <= n; ++i) {
                    TValue* a = Arg(i);
                    args.push_back(a ? *a : tvNil());
                }
                std::vector<TValue> rr;
                CallHelperWithResults(h, args, rr);
                for (auto& tv : rr) PushTV(tv);
                return (int)rr.size();
            }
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
        if (ks == "GetObjects" || ks == "GetObjectsAsync" || ks == "GetObjectsAllOrNone") {
            uint64_t h = FindHelperClosure("get_objects_impl");
            if (h) {
                PushTV(tvObj(h, TT_FUNCTION));
                return 1;
            }
        }
        if (ks == "GetObjectsList") {
            uint64_t h = FindHelperClosure("get_objects_list_impl");
            if (h) {
                PushTV(tvObj(h, TT_FUNCTION));
                return 1;
            }
        }
    }
    if (keyIsString && ks == "GetUserAgent" && InstanceClassIs(self, "HttpService")) {
        uint64_t h = FindHelperClosure("get_user_agent");
        if (h) {
            PushTV(tvObj(h, TT_FUNCTION));
            return 1;
        }
    }
    if (keyIsString && InstanceClassIs(self, "MemStorageService")) {
        const char* helperName = nullptr;
        if (ks == "SetItem") helperName = "mem_set_item";
        else if (ks == "GetItem") helperName = "mem_get_item";
        else if (ks == "HasItem") helperName = "mem_has_item";
        else if (ks == "RemoveItem") helperName = "mem_remove_item";
        if (helperName) {
            uint64_t h = FindHelperClosure(helperName);
            if (h) {
                PushTV(tvObj(h, TT_FUNCTION));
                return 1;
            }
        }
    }
    if (keyIsString && InstanceClassIs(self, "UserGameSettings")) {
        const char* helperName = nullptr;
        if (ks == "SetTutorialState") helperName = "tutorial_set";
        else if (ks == "GetTutorialState") helperName = "tutorial_get";
        if (helperName) {
            uint64_t h = FindHelperClosure(helperName);
            if (h) {
                PushTV(tvObj(h, TT_FUNCTION));
                return 1;
            }
        }
    }
    if (!g_origInstanceIndexFn) return RaiseLuaError("instance index unavailable");
    typedef int (__fastcall *MetaFn)(void*);
    if (keyIsString) {
        uint64_t inst = 0;
        if (RBXVM::TryGetInstance(*self, inst)) {
            uint32_t oldFlags = 0;
            uint64_t desc = ScriptableOverrideApply(inst, ks, oldFlags);
            if (desc) {
                int r = 0;
                try {
                    r = ((MetaFn)g_origInstanceIndexFn)(Lv);
                } catch (...) {
                    ScriptableOverrideRestore(desc, oldFlags);
                    throw;
                }
                ScriptableOverrideRestore(desc, oldFlags);
                return r;
            }
        }
    }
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
        LRET(tvNil());
    }
    if (a->tt != TT_FUNCTION) LRET(tvNil());
    g_gameNamecallHook = a->val;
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

static uint64_t g_origDebugInfoFn = 0;
static uint64_t g_patchedDebugInfoClosure = 0;

// The engine's native debug.info is shared by every game script. Only take
// over the call when a level resolves to the raw backup body of a hooked native
// C closure: that frame is reported as the hooked target closure so debug.info
// keeps observing the original closure identity while a hook is active. Every
// other call goes straight to the native implementation.
static bool DebugInfoArgLevel(const TValue* a, int& levelOut) {
    if (!a) return false;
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
    if (d != d || d >= 2147483648.0 || d < 0.0) return false;
    levelOut = (int)d;
    return true;
}

static bool DebugInfoLevelNeedsOrigin(uint64_t L, int level) {
    uint64_t ci = rd64(L + R::L_Ci);
    uint64_t base = rd64(L + R::L_BaseCi);
    if (!ci || !base || ci < base) return false;
    uint64_t cur = ci;
    for (int i = 0; i < level; ++i) {
        if (cur <= base) return false;
        cur -= R::Ci_Size;
    }
    uint64_t fslot = rd64(cur + R::Ci_Func);
    if (fslot < 0x10000) return false;
    TValue fv = *(TValue*)fslot;
    if (fv.tt != TT_FUNCTION || fv.val < 0x10000) return false;
    return GetNativeHookFrameOrigin(fv.val) != 0;
}

int __fastcall DebugInfoLevelTrampoline(void* Lv) {
    uint64_t L = (uint64_t)Lv;
    ApiCallGuard apiGuard(L);
    if (!apiGuard.ok) {
        typedef int (__fastcall *DbgInfo_t)(void*);
        return g_origDebugInfoFn ? ((DbgInfo_t)g_origDebugInfoFn)(Lv) : 0;
    }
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
    TValue* a1 = Arg(1);
    int level = 0;
    if (DebugInfoArgLevel(a1, level) && DebugInfoLevelNeedsOrigin(L, level)) {
        ElevateThreadCaps(L, false);
        return fn_debug_info(Lv);
    }
    typedef int (__fastcall *DbgInfo_t)(void*);
    return g_origDebugInfoFn ? ((DbgInfo_t)g_origDebugInfoFn)(Lv) : 0;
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

static void RestoreInstanceDirectAccess() {
    if (g_instanceDirectAccessAddr <= 0x10000) return;
    __try {
        wr64(g_instanceDirectAccessAddr + 0x30, g_savedDirectIndex);
        wr64(g_instanceDirectAccessAddr + 0x38, g_savedDirectNewindex);
        wr64(g_instanceDirectAccessAddr + 0x40, g_savedDirectNamecall);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    g_instanceDirectAccessAddr = 0;
    g_savedDirectIndex = 0;
    g_savedDirectNewindex = 0;
    g_savedDirectNamecall = 0;
}

void ResetInstanceHooks() {
    {
        std::lock_guard<std::mutex> lk(g_roStateMutex);
        g_roSavedStates.clear();
    }
    RestoreInstanceDirectAccess();
    g_gameNamecallHook = 0;
    g_gameIndexHook = 0;
    g_httpGetClosure = tvNil();
    g_httpPostClosure = tvNil();
    g_gameUserdata = tvNil();
    g_getServiceMethodClosure = tvNil();
    g_patchedIndexClosure = 0;
    g_patchedNamecallClosure = 0;
    g_origDebugInfoFn = 0;
    g_patchedDebugInfoClosure = 0;
}

static bool SafeWriteTV(uint64_t addr, TValue tv) {
    __try {
        *(TValue*)addr = tv;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Roblox compiles game scripts with GETUDATAKS/NAMECALLUDATA, which call the
// VM's per-tag direct-access callbacks in global_State::udatadirect instead of
// going through the metatable's __index/__namecall closures. Disable those
// callbacks for the Instance userdata tag so the VM deoptimizes the opcodes to
// GETTABLEKS/NAMECALL and routes through the trampolines installed below. The
// entry is located by matching its copied __index metamethod TValue against the
// Instance metatable's __index closure, so no build-specific offset is needed.
static bool DisableInstanceDirectAccess(uint64_t L, uint64_t mtIndexClosure) {
    if (L < 0x10000 || mtIndexClosure < 0x10000) return false;
    uint64_t global = 0;
    __try { global = rd64(L + 0x20); } __except (EXCEPTION_EXECUTE_HANDLER) { global = 0; }
    if (global < 0x10000) return false;
    uint64_t found = 0;
    __try {
        for (uint64_t off = 0x600; off < 0x8000; off += 8) {
            uint64_t a = global + off;
            if (rd64(a) != mtIndexClosure) continue;
            if (rd32(a + 12) != TT_FUNCTION) continue;
            if (rd32(a + 0x2C) != TT_FUNCTION) continue;
            uint64_t indexFn = rd64(a + 0x30);
            if (indexFn <= 0x10000) continue;
            found = a;
            break;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { found = 0; }
    if (!found) {
        logf("instance hooks: direct-access entry not found");
        return false;
    }
    g_instanceDirectAccessAddr = found;
    g_savedDirectIndex = rd64(found + 0x30);
    g_savedDirectNewindex = rd64(found + 0x38);
    g_savedDirectNamecall = rd64(found + 0x40);
    wr64(found + 0x30, 0);
    wr64(found + 0x38, 0);
    wr64(found + 0x40, 0);
    logf("instance hooks: direct access disabled at gs+0x%llX (idx=%llX nw=%llX nc=%llX)",
         (unsigned long long)(found - global), (unsigned long long)g_savedDirectIndex,
         (unsigned long long)g_savedDirectNewindex, (unsigned long long)g_savedDirectNamecall);
    return true;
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
    DisableInstanceDirectAccess((uint64_t)g_lua.L, mtIndex.val);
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
    // Patch the shared native debug.info closure so game scripts observe the
    // original closure identity for frames running a hooked closure's backup.
    {
        if (CallHelper("rawget_key", { tvObj(g_lua.gt, TT_TABLE), MakeString("debug") }, rr) &&
            !rr.empty() && rr[0].tt == TT_TABLE) {
            TValue dbgTv = rr[0];
            if (CallHelper("rawget_key", { dbgTv, MakeString("info") }, rr) &&
                !rr.empty() && rr[0].tt == TT_FUNCTION && rr[0].val > 0x10000) {
                uint64_t cl = rr[0].val;
                if (rd8(cl + R::Closure_IsC) != 0) {
                    uint64_t cur = rd64(cl + R::Closure_CFn);
                    if (cur != (uint64_t)&DebugInfoLevelTrampoline) g_origDebugInfoFn = cur;
                    g_patchedDebugInfoClosure = cl;
                    RootLuaValue(rr[0]);
                    wr64(cl + R::Closure_CFn, (uint64_t)&DebugInfoLevelTrampoline);
                }
            }
        }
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

static bool ReadFlagKey(uint64_t node, char* out, size_t cap, size_t& len) {
    len = 0;
    if (node < 0x10000 || cap < 2) return false;
    __try {
        uint64_t base = node + R::FastFlagNodeKey;
        uint64_t slen = *(volatile uint64_t*)(base + 0x10);
        uint64_t scap = *(volatile uint64_t*)(base + 0x18);
        if (slen == 0 || slen > 256 || slen > scap) return false;
        const char* data = (const char*)base;
        if (scap >= 16) data = *(const char* const*)base;
        if (!data) return false;
        size_t n = (size_t)slen;
        if (n >= cap) n = cap - 1;
        memcpy(out, data, n);
        out[n] = 0;
        len = n;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static uint32_t* FindIntFastFlag(const char* name) {
    if (!g_exe || !name) return nullptr;
    uint64_t reg = SafeRd64(g_exe + R::FastFlagRegistry);
    if (reg < 0x10000) return nullptr;
    uint64_t sentinel = SafeRd64(reg + R::FastFlagEnd);
    uint64_t buckets = SafeRd64(reg + R::FastFlagBuckets);
    uint64_t mask = SafeRd64(reg + R::FastFlagMask);
    if (buckets < 0x10000 || mask == 0 || mask > 0x200000ULL) return nullptr;
    const size_t wantLen = strlen(name);
    for (uint64_t i = 0; i <= mask; ++i) {
        uint64_t bucket = buckets + i * R::FastFlagBucketStride;
        uint64_t tail = SafeRd64(bucket + R::FastFlagBucketTail);
        uint64_t head = SafeRd64(bucket + R::FastFlagBucketHead);
        if (tail == sentinel && head == sentinel) continue;
        uint64_t node = (head > 0x10000 && head != sentinel) ? head : tail;
        for (int depth = 0; depth < 64 && node > 0x10000 && node != sentinel; ++depth) {
            char key[128];
            size_t len = 0;
            if (ReadFlagKey(node, key, sizeof(key), len) && len == wantLen && memcmp(key, name, wantLen) == 0) {
                uint64_t desc = SafeRd64(node + R::FastFlagNodeDescriptor);
                uint32_t type = 0;
                if (desc > 0x10000 && SafeReadU32(desc + R::FastFlagDescriptorType, type) && type == R::FastFlagTypeInt) {
                    uint64_t storage = SafeRd64(desc + R::FastFlagDescriptorStorage);
                    if (storage > 0x10000) {
                        uint32_t probe = 0;
                        if (SafeReadU32(storage, probe)) return (uint32_t*)storage;
                    }
                }
                return nullptr;
            }
            uint64_t next = SafeRd64(node + R::FastFlagNodeNext);
            if (next == node) break;
            node = next;
        }
    }
    return nullptr;
}

int __fastcall fn_getfpscap(void*) {
    static uint32_t* cached = nullptr;
    uint32_t* p = cached;
    if (!p) { p = FindIntFastFlag("TaskSchedulerTargetFps"); cached = p; }
    if (p) {
        uint32_t v = 0;
        if (SafeReadU32((uint64_t)p, v)) {
            g_fpsCap = (int)v;
            LRET(tvNum((double)v));
        }
    }
    LRET(tvNum((double)g_fpsCap));
}

int __fastcall fn_clearteleportqueue(void*) {
    ClearTeleportQueue();
    return 0;
}

int __fastcall fn_setfpscap(void*) {
    double d = 0;
    if (!ReadNumberArg(1, d)) LRET(tvNil());
    if (!std::isfinite(d)) return RaiseLuaError("fps cap must be a finite number");
    int v = (int)d;
    if (v < 0) v = 0;
    if (v > 10000) v = 10000;
    g_fpsCap = v;
    static uint32_t* cached = nullptr;
    uint32_t* p = cached;
    if (!p) { p = FindIntFastFlag("TaskSchedulerTargetFps"); cached = p; }
    if (p) {
        __try { *(volatile uint32_t*)p = (uint32_t)v; }
        __except (EXCEPTION_EXECUTE_HANDLER) { cached = nullptr; }
    }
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
    uint64_t p = a->val;
    if (p < 0x10000) return 0;
    uint8_t flags = rd8(p + R::Table_Readonly);
    if (ro) {
        // Re-freezing a metamethod table restores its inline metamethod cache
        // (including executor-patched cached slots such as the Instance
        // namecall wrapper). Plain tables use hash-based metamethod lookups.
        bool restored = false;
        {
            std::lock_guard<std::mutex> lk(g_roStateMutex);
            auto it = g_roSavedStates.find(p);
            if (it != g_roSavedStates.end()) {
                wr8(p + R::Table_Readonly, it->second.flags);
                wr8(p + 0x07, it->second.tmcache);
                g_roSavedStates.erase(it);
                restored = true;
            }
        }
        if (!restored) {
            wr8(p + R::Table_Readonly, 0);
            wr8(p + R::Table_Readonly, 1);
            wr8(p + 0x07, 0);
        }
    } else {
        if (flags & 2) {
            std::lock_guard<std::mutex> lk(g_roStateMutex);
            if (g_roSavedStates.find(p) == g_roSavedStates.end()) {
                ReadonlySavedState st;
                st.flags = flags;
                st.tmcache = rd8(p + 0x07);
                st.array = rd64(p + 0x28);
                g_roSavedStates[p] = st;
            }
        }
        wr8(p + R::Table_Readonly, 0);
        wr8(p + 0x07, 0);
    }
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

static bool CallFireClickFn(uint64_t fn, uint64_t inst, float dist, uint64_t player) {
    __try {
        typedef void(__fastcall* FireClick_t)(void*, float, void*);
        ((FireClick_t)fn)((void*)inst, dist, (void*)player);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool CallFireHoverFn(uint64_t fn, uint64_t inst, uint64_t player) {
    __try {
        typedef void(__fastcall* FireHover_t)(void*, void*);
        ((FireHover_t)fn)((void*)inst, (void*)player);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int __fastcall fn_fireclickdetector(void*) {
    TValue* a = Arg(1);
    uint64_t inst = 0;
    if (!a || !RBXVM::TryGetInstance(*a, inst) || !inst)
        return RaiseLuaError("expected ClickDetector");
    if (!InstanceClassIs(a, "ClickDetector"))
        return RaiseLuaError("expected ClickDetector");
    double distance = std::numeric_limits<double>::infinity();
    TValue* da = Arg(2);
    if (da && da->tt != TT_NIL) {
        if (da->tt != TT_NUMBER) return RaiseLuaError("expected a nonnegative distance");
        memcpy(&distance, &da->val, 8);
        if (std::isnan(distance) || distance < 0) return RaiseLuaError("expected a nonnegative distance");
    }
    std::string event = "MouseClick";
    TValue* ea = Arg(3);
    if (ea && ea->tt != TT_NIL) {
        if (ea->tt != TT_STRING) return RaiseLuaError("invalid ClickDetector event");
        event = ReadTString(ea->val);
    }
    int kind = -1;
    if (event == "MouseClick") kind = 0;
    else if (event == "RightMouseClick") kind = 1;
    else if (event == "MouseHoverEnter") kind = 2;
    else if (event == "MouseHoverLeave") kind = 3;
    else return RaiseLuaError("invalid ClickDetector event");
    std::vector<TValue> pr;
    uint64_t player = 0;
    if (!CallHelper("get_local_player", {}, pr) || pr.empty() || !RBXVM::TryGetInstance(pr[0], player) || !player)
        return RaiseLuaError("LocalPlayer is unavailable");
    float fdist = std::isinf(distance) ? -std::numeric_limits<float>::infinity() : (float)distance;
    bool ok = false;
    if (kind == 0) ok = CallFireClickFn(g_exe + R::FireMouseClick, inst, fdist, player);
    else if (kind == 1) ok = CallFireClickFn(g_exe + R::FireRightMouseClick, inst, fdist, player);
    else if (kind == 2) ok = CallFireHoverFn(g_exe + R::FireMouseHoverEnter, inst, player);
    else ok = CallFireHoverFn(g_exe + R::FireMouseHoverLeave, inst, player);
    if (!ok) return RaiseLuaError("fireclickdetector failed");
    return 0;
}

int __fastcall fn_messagebox(void*) {
    std::string msg = ArgStr(1);
    std::string title = ArgIsNil(2) ? std::string("bewst.me") : ArgStr(2);
    if (title.empty()) title = "bewst.me";
    if (msg.empty()) msg = " ";
    UINT flags = MB_OK | MB_SETFOREGROUND | MB_TOPMOST;
    TValue* fa = Arg(3);
    if (fa && fa->tt == TT_NUMBER) {
        double d = 0;
        memcpy(&d, &fa->val, 8);
        if (std::isfinite(d)) flags = (UINT)d | MB_TOPMOST;
    }
    std::wstring wm = Utf8ToWide(msg), wt = Utf8ToWide(title);
    int result = MessageBoxW(nullptr, wm.c_str(), wt.c_str(), flags);
    LRET(tvNum((double)result));
}

namespace {
std::mutex g_consoleMutex;
bool g_consoleAllocated = false;

HANDLE OpenConsoleHandle(const wchar_t* name) {
    return CreateFileW(name, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                       nullptr, OPEN_EXISTING, 0, nullptr);
}

bool EnsureConsoleLocked() {
    HWND wnd = GetConsoleWindow();
    if (wnd) {
        ShowWindow(wnd, SW_SHOW);
        return true;
    }
    if (!AllocConsole()) return false;
    g_consoleAllocated = true;
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    std::wstring wt = Utf8ToWide(g_consoleTitle);
    SetConsoleTitleW(wt.c_str());
    wnd = GetConsoleWindow();
    if (wnd) ShowWindow(wnd, SW_SHOW);
    return true;
}

void ConsoleWriteLocked(const std::string& text) {
    if (!EnsureConsoleLocked()) return;
    HANDLE h = OpenConsoleHandle(L"CONOUT$");
    if (h == INVALID_HANDLE_VALUE) return;
    std::wstring w = Utf8ToWide(text);
    if (!w.empty()) {
        DWORD written = 0;
        WriteConsoleW(h, w.data(), (DWORD)w.size(), &written, nullptr);
    }
    CloseHandle(h);
}
} // namespace

int __fastcall fn_rconsolecreate(void*) {
    std::lock_guard<std::mutex> lk(g_consoleMutex);
    EnsureConsoleLocked();
    return 0;
}

int __fastcall fn_rconsoleshow(void*) {
    std::lock_guard<std::mutex> lk(g_consoleMutex);
    EnsureConsoleLocked();
    return 0;
}

int __fastcall fn_rconsolehide(void*) {
    std::lock_guard<std::mutex> lk(g_consoleMutex);
    if (HWND wnd = GetConsoleWindow()) ShowWindow(wnd, SW_HIDE);
    return 0;
}

int __fastcall fn_rconsoledestroy(void*) {
    std::lock_guard<std::mutex> lk(g_consoleMutex);
    if (g_consoleAllocated || GetConsoleWindow()) FreeConsole();
    g_consoleAllocated = false;
    return 0;
}

int __fastcall fn_rconsoleclear(void*) {
    std::lock_guard<std::mutex> lk(g_consoleMutex);
    if (!EnsureConsoleLocked()) return 0;
    HANDLE h = OpenConsoleHandle(L"CONOUT$");
    if (h == INVALID_HANDLE_VALUE) return 0;
    CONSOLE_SCREEN_BUFFER_INFO csbi{};
    if (GetConsoleScreenBufferInfo(h, &csbi)) {
        COORD home{ 0, 0 };
        DWORD cells = (DWORD)csbi.dwSize.X * (DWORD)csbi.dwSize.Y;
        DWORD written = 0;
        FillConsoleOutputCharacterW(h, L' ', cells, home, &written);
        FillConsoleOutputAttribute(h, csbi.wAttributes, cells, home, &written);
        SetConsoleCursorPosition(h, home);
    }
    CloseHandle(h);
    return 0;
}

int __fastcall fn_rconsoleprint(void*) {
    std::string s = ArgStr(1);
    logf("[rconsole] %s", s.c_str());
    std::lock_guard<std::mutex> lk(g_consoleMutex);
    ConsoleWriteLocked(s);
    return 0;
}

int __fastcall fn_rconsolesettitle(void*) {
    std::string title = ArgStr(1);
    if (!title.empty()) g_consoleTitle = title;
    std::lock_guard<std::mutex> lk(g_consoleMutex);
    if (HWND wnd = GetConsoleWindow()) {
        std::wstring wt = Utf8ToWide(g_consoleTitle);
        SetConsoleTitleW(wt.c_str());
        (void)wnd;
    }
    return 0;
}

int __fastcall fn_rconsoleinput(void*) {
    std::lock_guard<std::mutex> lk(g_consoleMutex);
    if (!EnsureConsoleLocked()) { PushString(""); return 1; }
    HANDLE h = OpenConsoleHandle(L"CONIN$");
    if (h == INVALID_HANDLE_VALUE) { PushString(""); return 1; }
    wchar_t buf[2048]{};
    DWORD read = 0;
    BOOL ok = ReadConsoleW(h, buf, (DWORD)(sizeof(buf) / sizeof(buf[0]) - 1), &read, nullptr);
    CloseHandle(h);
    if (!ok) { PushString(""); return 1; }
    while (read > 0 && (buf[read - 1] == L'\r' || buf[read - 1] == L'\n')) --read;
    buf[read] = 0;
    PushString(WideToUtf8(std::wstring(buf, read)));
    return 1;
}

namespace {
bool IsExtendedKey(int vk) {
    switch (vk) {
    case VK_LEFT: case VK_UP: case VK_RIGHT: case VK_DOWN:
    case VK_INSERT: case VK_DELETE: case VK_HOME: case VK_END:
    case VK_PRIOR: case VK_NEXT: case VK_RCONTROL: case VK_RMENU:
    case VK_LWIN: case VK_RWIN: case VK_APPS: case VK_SNAPSHOT:
    case VK_DIVIDE: case VK_NUMLOCK:
        return true;
    default:
        return false;
    }
}

std::string LowerAscii(std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
    return s;
}

int ResolveVirtualKey(const std::string& input) {
    std::string s = input;
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(s.begin());
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.pop_back();
    if (s.empty()) return 0;
    if (s.size() > 2 && (s[0] == '0') && (s[1] == 'x' || s[1] == 'X')) {
        char* end = nullptr;
        long v = strtol(s.c_str() + 2, &end, 16);
        if (end && *end == 0 && v > 0 && v < 256) return (int)v;
    }
    std::string low = LowerAscii(s);
    for (const char* prefix : { "enum.keycode.", "keycode.", "vk_", "vk" }) {
        size_t n = strlen(prefix);
        if (low.size() > n && low.compare(0, n, prefix) == 0) { low = low.substr(n); break; }
    }
    static const struct { const char* name; int vk; } kNames[] = {
        { "backspace", 0x08 }, { "tab", 0x09 }, { "return", 0x0D }, { "enter", 0x0D },
        { "shift", 0x10 }, { "lshift", 0xA0 }, { "leftshift", 0xA0 }, { "rshift", 0xA1 }, { "rightshift", 0xA1 },
        { "ctrl", 0x11 }, { "control", 0x11 }, { "lctrl", 0xA2 }, { "leftcontrol", 0xA2 }, { "rctrl", 0xA3 }, { "rightcontrol", 0xA3 },
        { "alt", 0x12 }, { "menu", 0x12 }, { "lalt", 0xA4 }, { "leftalt", 0xA4 }, { "ralt", 0xA5 }, { "rightalt", 0xA5 },
        { "pause", 0x13 }, { "capslock", 0x14 }, { "caps", 0x14 }, { "escape", 0x1B }, { "esc", 0x1B },
        { "space", 0x20 }, { "spacebar", 0x20 }, { "pageup", 0x21 }, { "prior", 0x21 }, { "pagedown", 0x22 }, { "next", 0x22 },
        { "end", 0x23 }, { "home", 0x24 }, { "left", 0x25 }, { "leftarrow", 0x25 }, { "up", 0x26 }, { "uparrow", 0x26 },
        { "right", 0x27 }, { "rightarrow", 0x27 }, { "down", 0x28 }, { "downarrow", 0x28 },
        { "printscreen", 0x2C }, { "snapshot", 0x2C }, { "insert", 0x2D }, { "delete", 0x2E }, { "del", 0x2E },
        { "lwin", 0x5B }, { "leftwindows", 0x5B }, { "rwin", 0x5C }, { "rightwindows", 0x5C }, { "apps", 0x5D },
        { "numlock", 0x90 }, { "scrolllock", 0x91 }, { "scroll", 0x91 },
        { "numpad0", 0x60 }, { "numpad1", 0x61 }, { "numpad2", 0x62 }, { "numpad3", 0x63 }, { "numpad4", 0x64 },
        { "numpad5", 0x65 }, { "numpad6", 0x66 }, { "numpad7", 0x67 }, { "numpad8", 0x68 }, { "numpad9", 0x69 },
        { "multiply", 0x6A }, { "add", 0x6B }, { "separator", 0x6C }, { "subtract", 0x6D }, { "decimal", 0x6E }, { "divide", 0x6F },
        { "semicolon", 0xBA }, { "equals", 0xBB }, { "comma", 0xBC }, { "minus", 0xBD }, { "period", 0xBE },
        { "slash", 0xBF }, { "backquote", 0xC0 }, { "grave", 0xC0 }, { "bracketleft", 0xDB }, { "backslash", 0xDC },
        { "bracketright", 0xDD }, { "quote", 0xDE },
    };
    for (const auto& e : kNames) if (low == e.name) return e.vk;
    if (low.size() >= 2 && low[0] == 'f') {
        char* end = nullptr;
        long n = strtol(low.c_str() + 1, &end, 10);
        if (end && *end == 0 && n >= 1 && n <= 24) return 0x70 + (int)n - 1;
    }
    if (low.size() == 1) {
        wchar_t ch = (wchar_t)low[0];
        if (ch >= 'a' && ch <= 'z') return (int)toupper(ch);
        if (ch >= '0' && ch <= '9') return (int)ch;
        SHORT v = VkKeyScanW(ch);
        if (v != -1) return (int)(v & 0xFF);
    }
    if (s.size() == 1) {
        SHORT v = VkKeyScanW((wchar_t)s[0]);
        if (v != -1) return (int)(v & 0xFF);
    }
    // Raw decimal virtual-key code.
    {
        char* end = nullptr;
        long v = strtol(s.c_str(), &end, 10);
        if (end && *end == 0 && v > 0 && v < 256) return (int)v;
    }
    return 0;
}

void SendKeyEvent(int vk, bool down) {
    if (vk <= 0 || vk > 255) return;
    INPUT in{};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = (WORD)vk;
    in.ki.wScan = (WORD)MapVirtualKeyW((UINT)vk, MAPVK_VK_TO_VSC);
    in.ki.dwFlags = (down ? 0 : KEYEVENTF_KEYUP) | (IsExtendedKey(vk) ? KEYEVENTF_EXTENDEDKEY : 0);
    SendInput(1, &in, sizeof(in));
}

int KeyArgVk() {
    TValue* a = Arg(1);
    if (!a) return 0;
    if (a->tt == TT_NUMBER) {
        double d = 0; memcpy(&d, &a->val, 8);
        int vk = (int)d;
        return (vk > 0 && vk < 256) ? vk : 0;
    }
    if (a->tt == TT_STRING) return ResolveVirtualKey(ReadTString(a->val));
    return 0;
}

void SendMouseInput(DWORD flags, LONG dx, LONG dy, DWORD data) {
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dx = dx;
    in.mi.dy = dy;
    in.mi.mouseData = data;
    in.mi.dwFlags = flags;
    SendInput(1, &in, sizeof(in));
}
} // namespace

int __fastcall fn_keypress(void*) {
    int vk = KeyArgVk();
    if (!vk) return RaiseLuaError("invalid key");
    SendKeyEvent(vk, true);
    return 0;
}
int __fastcall fn_keyrelease(void*) {
    int vk = KeyArgVk();
    if (!vk) return RaiseLuaError("invalid key");
    SendKeyEvent(vk, false);
    return 0;
}
int __fastcall fn_keyclick(void*) {
    int vk = KeyArgVk();
    if (!vk) return RaiseLuaError("invalid key");
    SendKeyEvent(vk, true);
    SendKeyEvent(vk, false);
    return 0;
}

int __fastcall fn_mousemoveabs(void*) {
    double x = 0, y = 0;
    if (!ReadNumberArg(1, x) || !ReadNumberArg(2, y) || !std::isfinite(x) || !std::isfinite(y))
        return RaiseLuaError("expected numeric coordinates");
    SetCursorPos((int)std::lround(x), (int)std::lround(y));
    return 0;
}
int __fastcall fn_mousemoverel(void*) {
    double x = 0, y = 0;
    if (!ReadNumberArg(1, x) || !ReadNumberArg(2, y) || !std::isfinite(x) || !std::isfinite(y))
        return RaiseLuaError("expected numeric coordinates");
    SendMouseInput(MOUSEEVENTF_MOVE, (LONG)std::lround(x), (LONG)std::lround(y), 0);
    return 0;
}
int __fastcall fn_mousescroll(void*) {
    double d = 0;
    if (!ReadNumberArg(1, d) || !std::isfinite(d)) return RaiseLuaError("expected numeric scroll amount");
    SendMouseInput(MOUSEEVENTF_WHEEL, 0, 0, (DWORD)(int)d);
    return 0;
}
int __fastcall fn_mouse1click(void*) { SendMouseInput(MOUSEEVENTF_LEFTDOWN, 0, 0, 0); SendMouseInput(MOUSEEVENTF_LEFTUP, 0, 0, 0); return 0; }
int __fastcall fn_mouse1press(void*) { SendMouseInput(MOUSEEVENTF_LEFTDOWN, 0, 0, 0); return 0; }
int __fastcall fn_mouse1release(void*) { SendMouseInput(MOUSEEVENTF_LEFTUP, 0, 0, 0); return 0; }
int __fastcall fn_mouse2click(void*) { SendMouseInput(MOUSEEVENTF_RIGHTDOWN, 0, 0, 0); SendMouseInput(MOUSEEVENTF_RIGHTUP, 0, 0, 0); return 0; }
int __fastcall fn_mouse2press(void*) { SendMouseInput(MOUSEEVENTF_RIGHTDOWN, 0, 0, 0); return 0; }
int __fastcall fn_mouse2release(void*) { SendMouseInput(MOUSEEVENTF_RIGHTUP, 0, 0, 0); return 0; }

static HWND DialogOwner() {
    HWND fg = GetForegroundWindow();
    if (fg) {
        DWORD pid = 0;
        GetWindowThreadProcessId(fg, &pid);
        if (pid == GetCurrentProcessId()) return fg;
    }
    return GetActiveWindow();
}

int __fastcall fn_openfiledialog(void*) {
    wchar_t buf[32768]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = DialogOwner();
    ofn.lpstrFilter = L"All Files\0*.*\0\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = (DWORD)(sizeof(buf) / sizeof(buf[0]));
    ofn.lpstrTitle = L"Open File - bewst.me";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
    if (!GetOpenFileNameW(&ofn)) LRET(tvNil());
    PushString(WideToUtf8(buf));
    return 1;
}

int __fastcall fn_openfilesdialog(void*) {
    std::vector<wchar_t> buf(65536, 0);
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = DialogOwner();
    ofn.lpstrFilter = L"All Files\0*.*\0\0";
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = (DWORD)buf.size();
    ofn.lpstrTitle = L"Open Files - bewst.me";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER | OFN_ALLOWMULTISELECT;
    if (!GetOpenFileNameW(&ofn)) LRET(tvNil());
    std::vector<std::wstring> files;
    const wchar_t* p = buf.data();
    std::wstring first(p);
    p += first.size() + 1;
    if (*p == 0) {
        files.push_back(first);
    } else {
        while (*p) {
            std::wstring name(p);
            p += name.size() + 1;
            files.push_back((std::filesystem::path(first) / name).wstring());
        }
    }
    size_t mark = TopOff();
    std::vector<TValue> args;
    args.push_back(tvNum((double)files.size()));
    for (const auto& f : files) {
        PushString(WideToUtf8(f));
        args.push_back(*(TValue*)(LTop() - 16));
    }
    std::vector<TValue> rr;
    bool ok = CallHelper("list_build", args, rr) && !rr.empty() && rr[0].tt == TT_TABLE;
    TValue out = ok ? rr[0] : tvNil();
    RestoreTopOff(mark);
    PushTV(out);
    return 1;
}

int __fastcall fn_openfolderdialog(void*) {
    BROWSEINFOW bi{};
    bi.hwndOwner = DialogOwner();
    bi.lpszTitle = L"Select Folder - bewst.me";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (!pidl) LRET(tvNil());
    wchar_t path[MAX_PATH]{};
    bool ok = SHGetPathFromIDListW(pidl, path) != FALSE;
    CoTaskMemFree(pidl);
    if (!ok) LRET(tvNil());
    PushString(WideToUtf8(path));
    return 1;
}

int __fastcall fn_savefiledialog(void*) {
    wchar_t buf[32768]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = DialogOwner();
    ofn.lpstrFilter = L"All Files\0*.*\0\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = (DWORD)(sizeof(buf) / sizeof(buf[0]));
    ofn.lpstrTitle = L"Save File - bewst.me";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
    if (!GetSaveFileNameW(&ofn)) LRET(tvNil());
    PushString(WideToUtf8(buf));
    return 1;
}

int __fastcall fn_queue_on_teleport(void*) {
    std::string s = ArgStr(1);
    if (!s.empty()) QueueTeleportScript(s);
    return 0;
}

int __fastcall fn_getcustomasset(void*) {
    std::filesystem::path p;
    std::string in = ArgStr(1);
    if (in.empty() || !ResolvePath(in, p)) { PushTV(tvNil()); PushString("invalid path"); return 2; }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(p, ec)) { PushTV(tvNil()); PushString("file not found"); return 2; }
    std::string data, err;
    if (!ReadFileAll(p, data, err, 64ULL * 1024ULL * 1024ULL)) { PushTV(tvNil()); PushString(err); return 2; }
    std::string hash;
    if (!ComputeHash("sha256", data, hash) || hash.empty()) {
        uint64_t h = 1469598103934665603ULL;
        for (unsigned char c : data) { h ^= c; h *= 1099511628211ULL; }
        char buf[32];
        snprintf(buf, sizeof(buf), "%016llX", (unsigned long long)h);
        hash = buf;
    }
    std::wstring ext = p.extension().wstring();
    std::wstring safeExt;
    if (!ext.empty() && ext.size() <= 12) {
        bool ok = true;
        for (size_t i = 1; i < ext.size(); ++i) {
            wchar_t c = ext[i];
            if (!((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9'))) { ok = false; break; }
        }
        if (ok && ext[0] == L'.') safeExt = ext;
    }
    std::wstring name = L"bewst_" + Utf8ToWide(hash.substr(0, 32)) + safeExt;
    wchar_t exePath[MAX_PATH]{};
    DWORD exeLen = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::filesystem::path exeDir = exeLen ? std::filesystem::path(exePath).parent_path() : std::filesystem::path();
    std::filesystem::path contentDir = exeDir / L"content";
    if (exeDir.empty() || !std::filesystem::is_directory(contentDir, ec)) {
        PushTV(tvNil()); PushString("Roblox content directory unavailable"); return 2;
    }
    std::filesystem::path target = contentDir / name;
    if (!std::filesystem::exists(target, ec)) {
        if (!WriteFileAtomic(target, data, err)) {
            // Fallback to direct write if atomic staging fails in the content folder.
            std::ofstream f(target, std::ios::binary | std::ios::trunc);
            if (!f) { PushTV(tvNil()); PushString(err); return 2; }
            f.write(data.data(), (std::streamsize)data.size());
            if (!f) { PushTV(tvNil()); PushString("failed to write custom asset"); return 2; }
        }
    }
    std::string url = "rbxasset://" + WideToUtf8(name);
    PushString(url);
    return 1;
}

int __fastcall fn_gethui(void*) {
    std::vector<TValue> r;
    if (CallHelper("gethui_impl", {}, r) && !r.empty() && r[0].tt != TT_NIL) LRET(r[0]);
    LRET(tvNil());
}

