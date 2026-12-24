#include "lua.hpp"
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <atomic>
#include "call_helpers.hpp"
#include "../bytecode/compiler.hpp"
#include "../crypto/crypto.hpp"
#include "../logging/logging.hpp"
#include "Luau/BytecodeUtils.h"

uint64_t g_exe = 0;
volatile LONG g_stage = 0;
LuaApi g_lua;
std::mutex g_luaMutex;
thread_local uint64_t g_cCallL = 0;
thread_local uint64_t g_cArgTop = 0;

// Executor identity 8 runs with Roblox's full capability mask so engine-facing
// helpers can resolve trusted services; script-visible gates (CoreGui access,
// privileged methods, etc.) still check the calling thread's identity.
static const uint64_t g_fullCaps = R::FullCapabilities;

uint64_t SafeRd64(uint64_t a) {
    __try { return rd64(a); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

int RawLoad(void* L, void* blob, const char* name, int env) {
    __try { return ((LuaVMLoad_t)(g_exe + R::LuaVMLoad))(L, blob, name, env); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -777; }
}

int RawResume(void* L, int nargs) {
    __try { return ((LuaResume_t)(g_exe + R::LuaResume))(L, nullptr, nargs); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -777; }
}

// Roblox's bytecode loader rewrites GETTABLEKS/SETTABLEKS/NAMECALL into the
// userdata-accelerated opcodes GETUDATAKS/SETUDATAKS/NAMECALLUDATA. For the
// unique Instance userdata tag those ops dispatch straight to native engine
// accessors, bypassing the metatable's __index/__namecall closures, so
// hookmetamethod(game, "__namecall"/"__index", ...) never sees real methods or
// properties. Convert them back to the generic opcodes in executor-loaded
// chunks only (engine/core scripts keep their accelerators untouched); the
// generic handlers invoke the metatable closures and behave identically.
namespace {
struct OpRewriteCounts {
    int protos = 0;
    int namecalls = 0;
    int fieldGets = 0;
    int fieldSets = 0;
};

// VM2-encoded pointer target for user-chunk Proto capabilities. Engine
// security filtering (e.g. DataModel:GetObjects, PluginSecurity members)
// consults the closure's Proto capability mask; executor-loaded chunks must
// carry the full executor mask.
uint64_t g_userChunkCapsMask = R::FullCapabilities;

int RevInternalOp[256];
bool RevInternalOpInit = false;

void InitInternalOpMap() {
    if (RevInternalOpInit) return;
    RevInternalOpInit = true;
    for (int i = 0; i < 256; ++i) RevInternalOp[i] = -1;
    if (!g_exe) return;
    const volatile uint8_t* lookup = (const volatile uint8_t*)(g_exe + R::OpcodeLookup);
    for (int v = 0; v < (int)LOP__COUNT; ++v) {
        uint8_t encoded = (uint8_t)((uint32_t)v * 227u);
        uint8_t internal = lookup[encoded];
        RevInternalOp[internal] = v;
    }
}

int InternalOpFor(LuauOpcode v) {
    if (!g_exe) return -1;
    uint8_t encoded = (uint8_t)((uint32_t)v * 227u);
    return (int)((const volatile uint8_t*)(g_exe + R::OpcodeLookup))[encoded];
}

void RewriteProtoTree(uint64_t proto, OpRewriteCounts& counts, int depth) {
    if (proto < 0x10000 || depth > 48) return;
    counts.protos++;
    __try {
        uint64_t capsField = proto + 0x70;
        wr64(capsField, capsField - (uint64_t)&g_userChunkCapsMask);
        uint64_t code = rd64(proto + 0x50);
        uint32_t nwords = rd32(proto + 0xB0);
        if (code > 0x10000 && nwords > 0 && nwords < 0x4000000u) {
            uint32_t i = 0;
            while (i < nwords) {
                uint32_t w = rd32(code + (uint64_t)i * 4);
                int internal = (int)(w & 0xFF);
                int v = RevInternalOp[internal & 0xFF];
                int len = 1;
                if (v >= 0) {
                    len = Luau::getOpLength((LuauOpcode)v);
                    if (len < 1) len = 1;
                }
                if (i + 1 < nwords) {
                    if (v == (int)LOP_NAMECALLUDATA) {
                        int ni = InternalOpFor(LOP_NAMECALL);
                        if (ni >= 0) {
                            uint32_t aux = rd32(code + (uint64_t)(i + 1) * 4) & 0xFFFFu;
                            wr32(code + (uint64_t)i * 4, (w & 0xFFFFFF00u) | (uint32_t)ni);
                            wr32(code + (uint64_t)(i + 1) * 4, aux);
                            counts.namecalls++;
                        }
                    } else if (v == (int)LOP_GETUDATAKS) {
                        int ni = InternalOpFor(LOP_GETTABLEKS);
                        if (ni >= 0) {
                            uint32_t aux = rd32(code + (uint64_t)(i + 1) * 4) & 0xFFFFu;
                            wr32(code + (uint64_t)i * 4, (w & 0xFFFFFF00u) | (uint32_t)ni);
                            wr32(code + (uint64_t)(i + 1) * 4, aux);
                            counts.fieldGets++;
                        }
                    } else if (v == (int)LOP_SETUDATAKS) {
                        int ni = InternalOpFor(LOP_SETTABLEKS);
                        if (ni >= 0) {
                            uint32_t aux = rd32(code + (uint64_t)(i + 1) * 4) & 0xFFFFu;
                            wr32(code + (uint64_t)i * 4, (w & 0xFFFFFF00u) | (uint32_t)ni);
                            wr32(code + (uint64_t)(i + 1) * 4, aux);
                            counts.fieldSets++;
                        }
                    }
                }
                i += (uint32_t)len;
            }
        }
        uint64_t children = rd64(proto + 0x18);
        uint32_t childCount = rd32(proto + 0xB4);
        if (children > 0x10000 && childCount > 0 && childCount < 65536u) {
            for (uint32_t j = 0; j < childCount; ++j) {
                uint64_t child = rd64(children + (uint64_t)j * 8);
                if (child > 0x10000) RewriteProtoTree(child, counts, depth + 1);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}
} // namespace

void RewriteLoadedChunkOpcodes(TValue closure) {
    if (closure.tt != TT_FUNCTION || closure.val < 0x10000) return;
    if (rd8(closure.val + R::Closure_IsC) != 0) return;
    InitInternalOpMap();
    uint64_t proto = rd64(closure.val + R::Closure_Proto);
    if (proto < 0x10000) return;
    OpRewriteCounts counts;
    RewriteProtoTree(proto, counts, 0);
}

bool EnsureLuaStack(uint64_t L, int slots) {
    if (L < 0x10000 || slots <= 0) return true;
    uint64_t oldStack = 0, argOff = 0;
    bool trackArg = false;
    __try {
        oldStack = rd64(L + R::L_Stack);
        if (g_cCallL == L && g_cArgTop >= oldStack) {
            argOff = g_cArgTop - oldStack;
            trackArg = true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    bool ok = false;
    __try {
        typedef void (__fastcall* GrowStack_t)(void*, int);
        ((GrowStack_t)(g_exe + R::LuaDGrowstack))((void*)L, slots);
        ok = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    if (ok && trackArg) {
        __try {
            uint64_t newStack = rd64(L + R::L_Stack);
            if (newStack != oldStack) g_cArgTop = newStack + argOff;
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    return ok;
}

std::string ReadTString(uint64_t ts) {
    if (ts < 0x10000) return "";
    uint32_t len = rd32(ts + 0x14);
    if (len > 0x4000000) return "";
    return std::string((const char*)(ts + 0x18), len);
}

bool TVToString(const TValue& tv, std::string& out) {
    switch (tv.tt) {
        case TT_NIL: out = "nil"; return true;
        case TT_BOOL: out = (uint32_t)tv.val ? "true" : "false"; return true;
        case TT_NUMBER: {
            double d; memcpy(&d, &tv.val, 8); char b[64];
            if (d == (long long)d && d > -1e15 && d < 1e15) snprintf(b, sizeof(b), "%lld", (long long)d);
            else snprintf(b, sizeof(b), "%.17g", d);
            out = b; return true;
        }
        case TT_STRING: out = ReadTString(tv.val); return true;
        case TT_LIGHTUD: { char b[32]; snprintf(b, sizeof(b), "userdata: %p", (void*)tv.val); out = b; return true; }
        case TT_TABLE: out = "table"; return true;
        case TT_FUNCTION: out = "function"; return true;
        case TT_USERDATA: out = "userdata"; return true;
        case TT_THREAD: out = "thread"; return true;
        case TT_BUFFER: out = "buffer"; return true;
        default: { char b[32]; snprintf(b, sizeof(b), "<type %d>", tv.tt); out = b; return true; }
    }
}

std::string TVString(const TValue& tv) {
    std::string s; TVToString(tv, s); return s;
}

static void PushAsciiChunk(const std::string& s) {
    // Safe for strings of length <= 511 without NUL or '%': the native helper
    // is lua_pushvfstring and copies a format string without conversions.
    ((LuaPushLStr_t)(g_exe + R::LuaPushLStr))((void*)CurL(), s.data(), s.size());
}

static bool PushComplexString(const std::string& s) {
    if (!FindHelper("str_b64_begin") || !FindHelper("str_b64_feed") || !FindHelper("str_b64_finish"))
        return false;
    std::string b64 = B64Encode(s);
    std::vector<TValue> rr;
    if (!CallHelper("str_b64_begin", {}, rr)) return false;
    size_t off = 0;
    uint64_t stack0 = rd64(CurL() + R::L_Stack);
    size_t markOff = (size_t)(LTop() - stack0);
    while (off < b64.size()) {
        const size_t kChunk = 480;
        const int kBatch = 4;
        // Keep all chunk strings on the stack while building the batch so GC
        // cannot collect them; recompute stack-relative offsets because chunk
        // pushes and helper calls may reallocate the Lua stack.
        SetTop(rd64(CurL() + R::L_Stack) + markOff);
        std::vector<TValue> args;
        for (int k = 0; k < kBatch && off < b64.size(); ++k) {
            std::string part = b64.substr(off, (std::min)(kChunk, b64.size() - off));
            off += part.size();
            PushAsciiChunk(part);
            args.push_back(*(TValue*)(LTop() - 16));
        }
        bool ok = CallHelper("str_b64_feed", args, rr);
        uint64_t newStack = rd64(CurL() + R::L_Stack);
        SetTop(newStack + markOff);
        if (!ok) return false;
    }
    rr.clear();
    if (!CallHelper("str_b64_finish", {}, rr) || rr.empty()) return false;
    PushTV(rr[0]);
    return true;
}

void PushString(const std::string& s) {
    // The native helper available in 0.751 is lua_pushvfstring: it formats its
    // second argument as a C format string into a 511-byte buffer, so it must
    // only be used for short plain strings. Binary, long, or '%'-containing
    // strings are assembled in Lua from base64 chunks.
    bool complex = s.size() > 511 || s.find('\0') != std::string::npos || s.find('%') != std::string::npos;
    if (complex && PushComplexString(s)) return;
    PushAsciiChunk(s);
}

TValue MakeString(const std::string& s) {
    PushString(s);
    uint64_t t = LTop();
    TValue tv = *(TValue*)(t - 16);
    SetTop(t - 16);
    return tv;
}

int RaiseLuaError(const char* msg) {
    typedef int (__cdecl* LuaLError_t)(void*, const char*, ...);
    auto fn = (LuaLError_t)(g_exe + R::LuaLError);
    if (!fn) return 0;
    return fn((void*)CurL(), "%s", msg ? msg : "error");
}

uint64_t CallerLuaEnvAtLevel(int level) {
    if (level <= 0) level = 1;
    uint64_t L = CurL();
    if (L < 0x10000) return g_lua.env;
    uint64_t result = g_lua.env;
    __try {
        uint64_t ci = rd64(L + R::L_Ci);
        uint64_t baseci = rd64(L + R::L_BaseCi);
        int count = 0;
        while (ci > baseci) {
            ci -= R::Ci_Size;
            uint64_t fslot = rd64(ci + R::Ci_Func);
            if (fslot < 0x10000) continue;
            TValue fv = *(TValue*)fslot;
            if (fv.tt != TT_FUNCTION || fv.val < 0x10000) continue;
            if (rd8(fv.val + R::Closure_IsC) != 0) continue;
            ++count;
            if (count >= level) {
                uint64_t env = rd64(fv.val + R::Closure_Env);
                if (env > 0x10000) result = env;
                break;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return result;
}

bool SetCallerLuaEnvAtLevel(int level, uint64_t env) {
    if (level <= 0) level = 1;
    if (env < 0x10000) return false;
    uint64_t L = CurL();
    if (L < 0x10000) return false;
    bool done = false;
    __try {
        uint64_t ci = rd64(L + R::L_Ci);
        uint64_t baseci = rd64(L + R::L_BaseCi);
        int count = 0;
        while (ci > baseci) {
            ci -= R::Ci_Size;
            uint64_t fslot = rd64(ci + R::Ci_Func);
            if (fslot < 0x10000) continue;
            TValue fv = *(TValue*)fslot;
            if (fv.tt != TT_FUNCTION || fv.val < 0x10000) continue;
            if (rd8(fv.val + R::Closure_IsC) != 0) continue;
            ++count;
            if (count >= level) {
                wr64(fv.val + R::Closure_Env, env);
                done = true;
                break;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        done = false;
    }
    return done;
}

bool IsActiveLuaState(uint64_t L) {
    if (L < 0x10000) return false;
    uint64_t active = (uint64_t)g_lua.L;
    if (active < 0x10000) return false;
    if (L == active) return true;
    bool ok = false;
    __try {
        uint64_t g1 = rd64(L + 0x20);
        uint64_t g2 = rd64(active + 0x20);
        ok = (g1 >= 0x10000 && g1 == g2);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    return ok;
}

static std::atomic<bool> g_apiOpen{true};
static std::atomic<int> g_apiReaders{0};
static thread_local int t_apiWriterDepth = 0;

ApiCallGuard::ApiCallGuard(uint64_t L) {
    if (t_apiWriterDepth > 0) {
        ok = IsActiveLuaState(L);
        return;
    }
    if (!g_apiOpen.load(std::memory_order_acquire)) return;
    g_apiReaders.fetch_add(1, std::memory_order_acq_rel);
    counted = true;
    if (!g_apiOpen.load(std::memory_order_acquire) || !IsActiveLuaState(L)) {
        g_apiReaders.fetch_sub(1, std::memory_order_release);
        counted = false;
        return;
    }
    ok = true;
}

ApiCallGuard::~ApiCallGuard() {
    if (counted) g_apiReaders.fetch_sub(1, std::memory_order_release);
}

ApiMutationGuard::ApiMutationGuard() {
    if (++t_apiWriterDepth == 1) {
        g_apiOpen.store(false, std::memory_order_release);
        for (int i = 0; i < 4000; ++i) {
            if (g_apiReaders.load(std::memory_order_acquire) == 0) break;
            Sleep(1);
        }
    }
}

ApiMutationGuard::~ApiMutationGuard() {
    if (--t_apiWriterDepth == 0) g_apiOpen.store(true, std::memory_order_release);
}

uint64_t CallerLuaEnv() {
    return CallerLuaEnvAtLevel(1);
}

void ElevateThreadCaps(uint64_t L, bool setIdentity) {
    if (L < 0x10000 || !g_exe) return;
    __try {
        uint64_t es = rd64(L + R::L_Extra);
        if (es > 0x10000) {
            if (setIdentity) {
                *(volatile uint64_t*)(es + R::Extra_Identity) = R::ThreadIdentity;
                *(volatile uint64_t*)(es + R::Extra_Capabilities) = g_fullCaps;
            } else if (*(volatile uint64_t*)(es + R::Extra_Identity) == R::ThreadIdentity) {
                // Refresh caps for identity-8 threads without undoing an
                // explicit setthreadidentity() downgrade.
                *(volatile uint64_t*)(es + R::Extra_Capabilities) = g_fullCaps;
            }
        }
        // Allow require() from executor/generated script environments.
        if (g_lua.sc > 0x10000) *(volatile uint32_t*)(g_lua.sc + 0xB58) = 1;
        // Default capability mask used when a Proto has encoded-null capabilities.
        *(volatile uint64_t*)(g_exe + R::DefaultCapsMask) = g_fullCaps;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

bool RunSync(const std::string& source, const char* chunkname, uint64_t envTable,
             const std::vector<TValue>& args, std::vector<TValue>& results, std::string& err) {
    results.clear();
    if (!g_lua.L) { err = "not initialized"; return false; }
    struct RootStackGuard {
        uint64_t prev;
        RootStackGuard() { prev = g_cCallL; g_cCallL = 0; }
        ~RootStackGuard() { g_cCallL = prev; }
    } rootStackGuard;
    uint64_t L = LT();
    ElevateThreadCaps(L, true);
    if (!EnsureLuaStack(L, (int)args.size() + 16)) {
        err = "lua stack overflow";
        return false;
    }
    uint64_t stack0 = rd64(L + R::L_Stack);
    uint64_t origTop = LTop();
    uint64_t base0 = LBase();
    if (origTop < stack0 || base0 < stack0) { err = "bad lua stack"; return false; }
    size_t topOff = (size_t)(origTop - stack0);

    auto topNow = [&]() -> uint64_t { return rd64(L + R::L_Stack) + topOff; };
    auto restoreIdle = [&](uint64_t topPtr) {
        uint64_t bci = rd64(L + R::L_BaseCi);
        wr64(L + R::L_Ci, bci);
        wr64(L + R::L_Base, rd64(bci));
        SetTop(topPtr);
        wr8(L + R::L_Status, 0);
        *(uint16_t*)(L + R::L_NCCalls) = 0;
        *(uint16_t*)(L + R::L_BaseCCalls) = 0;
    };

    int envIdx = 0;
    uint64_t p = origTop;
    if (envTable) {
        *(TValue*)p = tvObj(envTable, TT_TABLE);
        envIdx = (int)((origTop - base0) / 16) + 1;
        p += 16;
    }
    for (const auto& a : args) { *(TValue*)p = a; p += 16; }
    SetTop(p);

    std::string bc;
    if (!CompileSource(source, bc, err)) { restoreIdle(topNow()); return false; }
    std::vector<uint8_t> blob(8 + bc.size());
    uint64_t magic = R::BytecodeMagic;
    memcpy(blob.data(), &magic, 8);
    memcpy(blob.data() + 8, bc.data(), bc.size());
    struct Blob { const void* data; size_t size; } bl{ blob.data(), blob.size() };

    int st = RawLoad((void*)L, &bl, chunkname, envIdx);
    if (st == -777) {
        err = "native exception in LuaVMLoad";
        restoreIdle(topNow());
        return false;
    }
    uint64_t t = LTop();
    uint64_t ot = topNow();
    if (st != 0) {
        TValue ev{};
        if (t > ot) ev = *(TValue*)(t - 16);
        err = TVString(ev);
        restoreIdle(ot);
        return false;
    }
    TValue closure = *(TValue*)(t - 16);
    // Only rewrite user chunks running in the executor environment; internal
    // bootstrap/helper/root chunks (g_lua.gt or "=ns_*") keep the native fast
    // paths so engine-facing helpers are not routed through user hooks.
    if (closure.tt == TT_FUNCTION && envTable == g_lua.env &&
        (!chunkname || strncmp(chunkname, "=ns_", 4) != 0)) {
        RewriteLoadedChunkOpcodes(closure);
    }
    if (envTable) {
        *(TValue*)ot = closure;
        SetTop(ot + 16 + args.size() * 16);
    } else {
        memmove((void*)(ot + 16), (void*)ot, args.size() * 16);
        *(TValue*)ot = closure;
        SetTop(ot + 16 + args.size() * 16);
    }

    int rs = RawResume((void*)L, (int)args.size());
    if (rs == -777) {
        err = "native exception in lua_resume";
        restoreIdle(topNow());
        return false;
    }
    uint64_t newTop = LTop();
    uint64_t ot2 = topNow();
    if (rs == 0) {
        size_t n = (newTop > ot2) ? (size_t)((newTop - ot2) / 16) : 0;
        if (n > 16) n = 16;
        for (size_t i = 0; i < n; ++i) results.push_back(*(TValue*)(ot2 + i * 16));
    } else {
        TValue ev{};
        if (newTop > ot2) ev = *(TValue*)(newTop - 16);
        err = TVString(ev);
        if (err.empty()) err = "lua error " + std::to_string(rs);
    }
    restoreIdle(ot2);
    return rs == 0;
}
