#include "../vm/api.hpp"
#include "../vm/call_helpers.hpp"
#include "../vm/closures.hpp"
#include "../logging/logging.hpp"
#include "../roblox/roblox.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

using namespace RBXVM;

namespace {

constexpr uint8_t kProtoProxyTag = 100;

uint64_t g_protoProxyMeta = 0;
std::unordered_map<uint64_t, uint64_t> g_protoProxies; // userdata -> Proto*
std::unordered_map<uint64_t, std::string> g_specialNames;

int64_t ArgInteger(int i, int64_t def = 0) {
    TValue* a = Arg(i);
    if (!a || a->tt != TT_NUMBER) return def;
    double d = 0;
    memcpy(&d, &a->val, 8);
    if (!std::isfinite(d)) return def;
    return (int64_t)d;
}

uint64_t FrameAtLevel(uint64_t L, int level) {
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

std::string SafeTString(uint64_t ts) {
    if (ts < 0x10000) return "";
    return ReadTString(ts);
}

bool PushList(const std::vector<TValue>& vals) {
    if (!FindHelper("list_build")) return false;
    size_t mark = TopOff();
    std::vector<TValue> hargs;
    hargs.reserve(vals.size() + 1);
    hargs.push_back(tvNum((double)vals.size()));
    for (auto& v : vals) hargs.push_back(v);
    std::vector<TValue> rr;
    if (!CallHelper("list_build", hargs, rr) || rr.empty()) {
        RestoreTopOff(mark);
        return false;
    }
    TValue table = rr[0];
    RestoreTopOff(mark);
    PushTV(table);
    return true;
}

bool PushPairTable(const std::vector<TValue>& kv) {
    if (!FindHelper("table_build")) return false;
    size_t mark = TopOff();
    std::vector<TValue> rr;
    if (!CallHelper("table_build", kv, rr) || rr.empty() || rr[0].tt != TT_TABLE) {
        RestoreTopOff(mark);
        return false;
    }
    TValue table = rr[0];
    RestoreTopOff(mark);
    PushTV(table);
    return true;
}

bool GetProtoFromProxy(uint64_t u, uint64_t& proto) {
    if (u < 0x10000) return false;
    auto it = g_protoProxies.find(u);
    if (it == g_protoProxies.end()) return false;
    proto = it->second;
    return proto > 0x10000;
}

struct ResolvedInfo {
    bool ok = false;
    bool isC = false;
    bool isProxy = false;
    uint64_t closure = 0;
    uint64_t proto = 0;
};

ResolvedInfo ResolveInfo(const TValue* a) {
    ResolvedInfo r;
    if (!a) return r;
    if (a->tt == TT_FUNCTION && a->val > 0x10000) {
        uint64_t cl = a->val;
        r.closure = cl;
        r.isC = rd8(cl + Closure::IsC) != 0;
        if (!r.isC) {
            r.proto = rd64(cl + Closure::Proto);
            if (r.proto < 0x10000) return r;
        }
        r.ok = true;
        return r;
    }
    if (a->tt == TT_USERDATA) {
        uint64_t proto = 0;
        if (GetProtoFromProxy(a->val, proto)) {
            r.isProxy = true;
            r.proto = proto;
            r.ok = true;
        }
    }
    return r;
}

bool ResolveProtoArg(const TValue* a, uint64_t& proto, uint64_t* closure) {
    ResolvedInfo r = ResolveInfo(a);
    if (!r.ok || r.isC) return false;
    proto = r.proto;
    if (closure) *closure = r.closure;
    return proto > 0x10000;
}

uint64_t MakeClosureWithProto(uint64_t parentClosure, uint64_t childProto) {
    uint64_t cl = 0;
    {
        std::lock_guard<std::mutex> lk(g_closurePoolMutex);
        if (!g_luaClosurePool.empty()) {
            cl = g_luaClosurePool.back();
            g_luaClosurePool.pop_back();
        }
    }
    if (!cl) return 0;
    uint64_t env = g_lua.env;
    if (parentClosure > 0x10000) env = rd64(parentClosure + Closure::Env);
    wr64(cl + Closure::Env, env);
    wr64(cl + Closure::Proto, childProto);
    wr8(cl + Closure::IsC, 0);
    wr8(cl + Closure::Nupvalues, 0);
    if (rd8(childProto + Proto::Nups) != 0) {
        *(TValue*)(cl + Closure::LuaUpRefs) = tvNil();
    }
    return cl;
}

bool PushProtoProxy(uint64_t proto) {
    if (!g_protoProxyMeta || proto < 0x10000) return false;
    typedef void* (__fastcall* NewUdataTagged_t)(void*, size_t, int);
    auto fn = (NewUdataTagged_t)(g_exe + R::LuaNewUdataTagged);
    void* data = nullptr;
    __try { data = fn((void*)CurL(), 8, (int)kProtoProxyTag); }
    __except (EXCEPTION_EXECUTE_HANDLER) { data = nullptr; }
    if (!data) return false;
    *(uint64_t*)data = proto;
    uint64_t u = (uint64_t)data - Udata::Data;
    g_protoProxies[u] = proto;
    // Enc.UDATA_META = VM1 in this target.
    wr64(u + Udata::Metatable, g_protoProxyMeta + (u + Udata::Metatable));
    // Keep the referenced Proto alive for as long as the proxy map can return it.
    if (uint64_t anchor = NewBlankClosure()) {
        if (EnsureLuaStack(CurL(), 4)) {
            size_t mark = TopOff();
            PushTV(tvObj(anchor, TT_FUNCTION));
            wr64(anchor + R::Closure_Proto, proto);
            wr8(anchor + 0x06, 0);
            RootFreshClosure(anchor);
            RestoreTopOff(mark);
        }
    }
    return true;
}

uint32_t ProtoCodeHash(uint64_t proto) {
    uint32_t h = 2166136261u;
    uint64_t code = ProtoCode(proto);
    int n = ProtoSizeCode(proto);
    if (code > 0x10000 && n > 0 && n < (1 << 20)) {
        for (int i = 0; i < n; ++i) {
            h ^= rd8(code + (uint64_t)i);
            h *= 16777619u;
        }
    } else {
        uint64_t v = proto ^ (uint64_t)ProtoSizeK(proto) * 1315423911ULL;
        h ^= (uint32_t)(v & 0xFFFFFFFFu);
        h *= 16777619u;
        h ^= (uint32_t)(v >> 32);
    }
    return h;
}

bool BuildDebugInfoTable(const ResolvedInfo& r, const TValue& funcVal, int currentLine, TValue& out) {
    std::string source = r.isC ? "=[C]" : "=?";
    std::string name;
    int nups = 0;
    int numparams = 0;
    int isVararg = 0;
    int linedefined = -1;
    if (r.isProxy) {
        uint64_t proto = r.proto;
        std::string s = SafeTString(ProtoSource(proto));
        if (!s.empty()) source = s;
        name = SafeTString(ProtoDebugName(proto));
        numparams = rd8(proto + Proto::NumParams);
        isVararg = rd8(proto + Proto::IsVarArg);
        linedefined = ProtoLineDefined(proto);
        nups = rd8(proto + Proto::Nups);
    } else if (r.isC) {
        nups = ClosureNupvalues(r.closure);
    } else {
        uint64_t proto = r.proto;
        if (proto > 0x10000) {
            std::string s = SafeTString(ProtoSource(proto));
            if (!s.empty()) source = s;
            name = SafeTString(ProtoDebugName(proto));
            numparams = rd8(proto + Proto::NumParams);
            isVararg = rd8(proto + Proto::IsVarArg);
            linedefined = ProtoLineDefined(proto);
        }
        nups = ClosureNupvalues(r.closure);
    }
    std::string what = r.isC ? "C" : "Lua";
    std::string shortSrc = source;
    if (!shortSrc.empty() && (shortSrc[0] == '=' || shortSrc[0] == '@')) shortSrc.erase(0, 1);
    if (shortSrc.size() > 60) shortSrc.resize(60);

    size_t mark = TopOff();
    auto KStr = [&](const std::string& s) -> TValue {
        PushString(s);
        return *(TValue*)(LTop() - 16);
    };
    auto KKey = [&](const char* s) -> TValue {
        PushString(s);
        return *(TValue*)(LTop() - 16);
    };
    std::vector<TValue> kv = {
        KKey("source"), KStr(source),
        KKey("short_src"), KStr(shortSrc),
        KKey("what"), KStr(what),
        KKey("func"), funcVal,
        KKey("currentline"), tvNum((double)currentLine),
        KKey("name"), KStr(name),
        KKey("nups"), tvNum((double)nups),
        KKey("numparams"), tvNum((double)numparams),
        KKey("is_vararg"), tvNum((double)isVararg),
        KKey("linedefined"), tvNum((double)linedefined),
    };
    std::vector<TValue> rr;
    bool ok = CallHelper("table_build", kv, rr) && !rr.empty();
    if (ok) out = rr[0];
    RestoreTopOff(mark);
    return ok;
}

} // namespace

void ResetDebugApiState() {
    g_protoProxyMeta = 0;
    g_protoProxies.clear();
    g_specialNames.clear();
}

int __fastcall fn_ns_set_special_name(void*) {
    TValue* a = Arg(1);
    TValue* b = Arg(2);
    if (!a || a->tt != TT_FUNCTION || !b || b->tt != TT_STRING) LRET(tvNil());
    g_specialNames[a->val] = ArgStr(2);
    LRET(tvBool(true));
}

// Matches Luau's luaL_checkinteger/level conversion for debug.info:
// numbers and numeric strings are accepted; NaN/negative/overflow values map
// to a negative level so the caller can raise "level can't be negative".
static bool ParseDebugInfoLevel(const TValue* a, int& levelOut) {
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
    else level = (int)d; // truncates toward zero, like lua_tointeger
    levelOut = level;
    return true;
}

static const char* DebugInfoTypeName(const TValue* a) {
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

int __fastcall fn_debug_info(void*) {
    TValue* a = Arg(1);
    if (!a) return RaiseLuaError("invalid argument #1 to 'info' (function or level expected)");
    TValue selfVal{};
    TValue baseVal{};
    bool haveCustom = false;
    std::string custom;
    if (a->tt == TT_NUMBER || a->tt == TT_STRING) {
        int level = 0;
        if (!ParseDebugInfoLevel(a, level))
            return RaiseLuaError("invalid argument #1 to 'info' (function or level expected)");
        if (level < 0)
            return RaiseLuaError("invalid argument #1 to 'info' (level can't be negative)");
        uint64_t frame = FrameAtLevel(CurL(), level);
        // Out-of-range levels return no values in native Luau.
        if (!frame) return 0;
        uint64_t fslot = rd64(frame + R::Ci_Func);
        if (fslot < 0x10000) return 0;
        TValue fv = *(TValue*)fslot;
        if (fv.tt != TT_FUNCTION) return 0;
        if (uint64_t origin = GetNativeHookFrameOrigin(fv.val)) fv.val = origin;
        selfVal = fv;
        baseVal = fv;
    } else if (a->tt == TT_FUNCTION) {
        selfVal = *a;
        baseVal = *a;
        uint64_t cl = a->val;
        auto sit = g_specialNames.find(cl);
        if (sit != g_specialNames.end()) {
            custom = sit->second;
            haveCustom = true;
        } else if (GetCClosureNameLookup(cl, custom)) {
            haveCustom = true;
        }
        uint64_t ov = GetClosureDebugOverrideChecked(cl);
        if (ov > 0x10000) baseVal = tvObj(ov, TT_FUNCTION);
    } else if (a->tt == TT_USERDATA) {
        // Executor extension: ProtoProxy userdata returned by debug.getproto
        // is introspectable with debug.info. Other userdata matches native
        // behavior and is rejected.
        uint64_t p = 0;
        if (!GetProtoFromProxy(a->val, p))
            return RaiseLuaError("invalid argument #1 to 'info' (function or level expected)");
        selfVal = *a;
        baseVal = *a;
    } else {
        return RaiseLuaError("invalid argument #1 to 'info' (function or level expected)");
    }

    bool isC = false, isProxy = false;
    uint64_t proto = 0, closure = 0;
    if (baseVal.tt == TT_FUNCTION) {
        ResolvedInfo r = ResolveInfo(&baseVal);
        if (!r.ok) return 0;
        isC = r.isC;
        isProxy = r.isProxy;
        proto = r.proto;
        closure = r.closure;
    } else if (baseVal.tt == TT_USERDATA) {
        uint64_t p = 0;
        if (!GetProtoFromProxy(baseVal.val, p)) return 0;
        isProxy = true;
        proto = p;
    } else {
        return 0;
    }

    std::string name;
    std::string shortSrc;
    int linedefined = -1;
    int numparams = 0;
    bool isVararg = false;
    if (isC) {
        shortSrc = "[C]";
        linedefined = -1;
        numparams = 0;
        isVararg = true;
    } else {
        if (proto < 0x10000) return 0;
        std::string src = SafeTString(ProtoSource(proto));
        if (src.empty()) src = "=?";
        shortSrc = src;
        if (!shortSrc.empty() && (shortSrc[0] == '=' || shortSrc[0] == '@')) shortSrc.erase(0, 1);
        name = SafeTString(ProtoDebugName(proto));
        linedefined = ProtoLineDefined(proto);
        numparams = rd8(proto + Proto::NumParams);
        isVararg = rd8(proto + Proto::IsVarArg) != 0;
    }
    if (haveCustom) name = custom;

    std::string opts = "snla";
    if (NArgs() >= 2) {
        TValue* o = Arg(2);
        if (!o) return RaiseLuaError("invalid argument #2 to 'info' (string expected, got nil)");
        if (o->tt == TT_STRING) opts = ReadTString(o->val);
        else if (o->tt == TT_NUMBER) opts = TVString(*o);
        else {
            std::string msg = std::string("invalid argument #2 to 'info' (string expected, got ") +
                              DebugInfoTypeName(o) + ")";
            return RaiseLuaError(msg.c_str());
        }
    }
    int pushed = 0;
    unsigned seen = 0;
    for (char ch : opts) {
        unsigned bit = 0;
        switch (ch) {
        case 'n': bit = 1u << 0; break;
        case 's': bit = 1u << 1; break;
        case 'l': bit = 1u << 2; break;
        case 'f': bit = 1u << 3; break;
        case 'a': bit = 1u << 4; break;
        default:
            return RaiseLuaError("invalid argument #2 to 'info' (invalid option)");
        }
        if (seen & bit)
            return RaiseLuaError("invalid argument #2 to 'info' (duplicate option)");
        seen |= bit;
        switch (ch) {
        case 'n': PushString(name); pushed++; break;
        case 's': PushString(shortSrc); pushed++; break;
        case 'l': PushTV(tvNum((double)linedefined)); pushed++; break;
        case 'f': PushTV(selfVal); pushed++; break;
        case 'a':
            PushTV(tvNum((double)numparams));
            PushTV(tvBool(isVararg));
            pushed += 2;
            break;
        }
    }
    return pushed;
}

int __fastcall fn_ns_set_proto_mt(void*) {
    TValue* a = Arg(1);
    if (!a || a->tt != TT_TABLE) return 0;
    g_protoProxyMeta = a->val;
    std::vector<TValue> rr;
    CallHelper("root_keep", { *a }, rr);
    return 0;
}

int __fastcall fn_ns_proto_index(void*) {
    TValue* a = Arg(1);
    if (!a || a->tt != TT_USERDATA) LRET(tvNil());
    uint64_t proto = 0;
    if (!GetProtoFromProxy(a->val, proto)) LRET(tvNil());
    std::string key = ArgStr(2);
    if (key == "CodeHash") LRET(tvNum((double)(int32_t)ProtoCodeHash(proto)));
    if (key == "Name") PushString(SafeTString(ProtoDebugName(proto)));
    else if (key == "Source") PushString(SafeTString(ProtoSource(proto)));
    else LRET(tvNil());
    return 1;
}

int __fastcall fn_ns_proto_info(void*) {
    TValue* a = Arg(1);
    if (!a || a->tt != TT_USERDATA) LRET(tvNil());
    uint64_t proto = 0;
    if (!GetProtoFromProxy(a->val, proto)) LRET(tvNil());
    ResolvedInfo r;
    r.ok = true;
    r.isProxy = true;
    r.proto = proto;
    TValue out{};
    if (!BuildDebugInfoTable(r, *a, -1, out)) LRET(tvNil());
    PushTV(out);
    return 1;
}

int __fastcall fn_debug_getconstant(void*) {
    uint64_t proto = 0;
    if (!ResolveProtoArg(Arg(1), proto, nullptr)) return RaiseLuaError("function has no constants");
    int64_t idx = ArgInteger(2, 0);
    int sizek = ProtoSizeK(proto);
    uint64_t k = ProtoConsts(proto);
    if (idx < 1 || idx > sizek || !k) return RaiseLuaError("invalid constant index");
    TValue v = *(TValue*)(k + (uint64_t)(idx - 1) * 16);
    PushTV(v);
    return 1;
}

int __fastcall fn_debug_getconstants(void*) {
    uint64_t proto = 0;
    if (!ResolveProtoArg(Arg(1), proto, nullptr)) return RaiseLuaError("function has no constants");
    int sizek = ProtoSizeK(proto);
    uint64_t k = ProtoConsts(proto);
    if (sizek < 0) sizek = 0;
    if (sizek > 65536) sizek = 65536;
    std::vector<TValue> vals;
    vals.reserve(sizek);
    for (int i = 0; i < sizek; ++i) {
        if (k) vals.push_back(*(TValue*)(k + (uint64_t)i * 16));
        else vals.push_back(tvNil());
    }
    if (!PushList(vals)) LRET(tvNil());
    return 1;
}

int __fastcall fn_debug_setconstant(void*) {
    uint64_t proto = 0;
    if (!ResolveProtoArg(Arg(1), proto, nullptr)) return RaiseLuaError("function has no constants");
    int64_t idx = ArgInteger(2, 0);
    TValue* val = Arg(3);
    int sizek = ProtoSizeK(proto);
    uint64_t k = ProtoConsts(proto);
    if (!val) return RaiseLuaError("value expected");
    if (idx < 1 || idx > sizek || !k) return RaiseLuaError("invalid constant index");
    TValue* slot = (TValue*)(k + (uint64_t)(idx - 1) * 16);
    if (slot->tt != val->tt) return RaiseLuaError("constant type mismatch");
    *slot = *val;
    if (val->tt == TT_STRING) {
        std::vector<TValue> rr;
        CallHelper("root_keep", { *val }, rr);
    }
    return 0;
}

int __fastcall fn_debug_getinfo(void*) {
    TValue* a = Arg(1);
    if (!a) LRET(tvNil());
    ResolvedInfo r;
    TValue funcVal = tvNil();
    if (a->tt == TT_FUNCTION) {
        r = ResolveInfo(a);
        if (!r.ok) LRET(tvNil());
        funcVal = *a;
    } else if (a->tt == TT_USERDATA) {
        r = ResolveInfo(a);
        if (!r.ok || !r.isProxy) LRET(tvNil());
        funcVal = *a;
    } else if (a->tt == TT_NUMBER) {
        int level = (int)ArgInteger(1, 0);
        uint64_t frame = FrameAtLevel(CurL(), level);
        if (!frame) LRET(tvNil());
        uint64_t fslot = rd64(frame + R::Ci_Func);
        if (fslot < 0x10000) LRET(tvNil());
        TValue fv = *(TValue*)fslot;
        if (fv.tt != TT_FUNCTION) LRET(tvNil());
        if (uint64_t origin = GetNativeHookFrameOrigin(fv.val)) fv.val = origin;
        r = ResolveInfo(&fv);
        if (!r.ok) LRET(tvNil());
        funcVal = fv;
    } else {
        LRET(tvNil());
    }
    TValue out{};
    if (!BuildDebugInfoTable(r, funcVal, -1, out)) LRET(tvNil());
    PushTV(out);
    return 1;
}

int __fastcall fn_debug_getproto(void*) {
    uint64_t proto = 0;
    uint64_t closure = 0;
    if (!ResolveProtoArg(Arg(1), proto, &closure)) return RaiseLuaError("function expected");
    int64_t idx = ArgInteger(2, 0);
    int sizep = ProtoSizeP(proto);
    uint64_t children = ProtoChildren(proto);
    if (idx < 1 || idx > sizep || !children) return RaiseLuaError("invalid proto index");
    uint64_t child = rd64(children + (uint64_t)(idx - 1) * 8);
    if (child < 0x10000) return RaiseLuaError("invalid proto index");
    bool active = false;
    TValue* a3 = NArgs() >= 3 ? Arg(3) : nullptr;
    if (a3 && a3->tt == TT_BOOL) active = (uint32_t)a3->val != 0;
    if (active) {
        // Active protos are returned as the real live closures that currently
        // use this proto (so upvalue links and environments stay intact).
        std::vector<TValue> closures;
        auto funcs = GcCollectBlocksOfType(CurL(), TT_FUNCTION);
        for (uint64_t cl : funcs) {
            if (cl < 0x10000) continue;
            if (rd8(cl + Closure::IsC) != 0) continue;
            if (rd64(cl + Closure::Proto) != child) continue;
            closures.push_back(tvObj(cl, TT_FUNCTION));
            if (closures.size() >= 256) break;
        }
        if (!PushList(closures)) LRET(tvNil());
        return 1;
    }
    if (!PushProtoProxy(child)) return RaiseLuaError("proto proxy allocation failed");
    return 1;
}

int __fastcall fn_debug_getprotos(void*) {
    uint64_t proto = 0;
    if (!ResolveProtoArg(Arg(1), proto, nullptr)) return RaiseLuaError("function expected");
    int sizep = ProtoSizeP(proto);
    uint64_t children = ProtoChildren(proto);
    if (sizep < 0) sizep = 0;
    if (sizep > 4096) sizep = 4096;
    size_t mark = TopOff();
    std::vector<TValue> vals;
    for (int i = 0; i < sizep; ++i) {
        uint64_t child = children ? rd64(children + (uint64_t)i * 8) : 0;
        if (child > 0x10000 && PushProtoProxy(child)) {
            vals.push_back(*(TValue*)(LTop() - 16));
        } else {
            vals.push_back(tvNil());
        }
    }
    std::vector<TValue> hargs;
    hargs.reserve(vals.size() + 1);
    hargs.push_back(tvNum((double)vals.size()));
    for (auto& v : vals) hargs.push_back(v);
    std::vector<TValue> rr;
    bool ok = CallHelper("list_build", hargs, rr) && !rr.empty();
    TValue table = ok ? rr[0] : tvNil();
    RestoreTopOff(mark);
    if (!ok) return RaiseLuaError("failed to build proto list");
    PushTV(table);
    return 1;
}

int __fastcall fn_debug_getstack(void*) {
    int level = (int)ArgInteger(1, 1);
    if (level < 1) return RaiseLuaError("invalid level");
    uint64_t frame = FrameAtLevel(CurL(), level);
    if (!frame) return RaiseLuaError("invalid level");
    uint64_t fslot = rd64(frame + R::Ci_Func);
    if (fslot < 0x10000) return RaiseLuaError("invalid level");
    TValue fv = *(TValue*)fslot;
    if (fv.tt != TT_FUNCTION || rd8(fv.val + Closure::IsC) != 0) return RaiseLuaError("level points to a C closure");
    uint64_t base = rd64(frame + 0x0);
    uint64_t top = rd64(frame + 0x10);
    if (base < 0x10000) return RaiseLuaError("invalid frame");
    if (top < base) top = base;
    size_t count = (size_t)((top - base) / 16);
    if (count > 256) count = 256;
    TValue* a2 = Arg(2);
    if (a2 && a2->tt == TT_NUMBER) {
        int64_t idx = ArgInteger(2, 0);
        if (idx < 1 || (size_t)idx > count) return RaiseLuaError("invalid stack index");
        PushTV(*(TValue*)(base + (uint64_t)(idx - 1) * 16));
        return 1;
    }
    std::vector<TValue> vals;
    vals.reserve(count);
    for (size_t i = 0; i < count; ++i) vals.push_back(*(TValue*)(base + i * 16));
    if (!PushList(vals)) LRET(tvNil());
    return 1;
}

int __fastcall fn_debug_setstack(void*) {
    int level = (int)ArgInteger(1, 1);
    if (level < 1) return RaiseLuaError("invalid level");
    int64_t idx = ArgInteger(2, 0);
    TValue* val = Arg(3);
    uint64_t frame = FrameAtLevel(CurL(), level);
    if (!frame) return RaiseLuaError("invalid level");
    uint64_t fslot = rd64(frame + R::Ci_Func);
    if (fslot < 0x10000) return RaiseLuaError("invalid level");
    TValue fv = *(TValue*)fslot;
    if (fv.tt != TT_FUNCTION || rd8(fv.val + Closure::IsC) != 0) return RaiseLuaError("level points to a C closure");
    if (!val) return RaiseLuaError("value expected");
    uint64_t base = rd64(frame + 0x0);
    uint64_t top = rd64(frame + 0x10);
    if (base < 0x10000) return RaiseLuaError("invalid frame");
    if (top < base) top = base;
    size_t count = (size_t)((top - base) / 16);
    if (count > 256) count = 256;
    if (idx < 1 || (size_t)idx > count) return RaiseLuaError("invalid stack index");
    *(TValue*)(base + (uint64_t)(idx - 1) * 16) = *val;
    return 0;
}

int __fastcall fn_debug_getupvalue(void*) {
    TValue* a = Arg(1);
    if (!a || a->tt != TT_FUNCTION) return RaiseLuaError("bad argument #1 to 'getupvalue' (function expected)");
    uint64_t cl = a->val;
    if (rd8(cl + Closure::IsC) != 0) return RaiseLuaError("function has no upvalues");
    int64_t idx = ArgInteger(2, 0);
    if (idx < 1 || idx > (int64_t)rd8(cl + Closure::Nupvalues)) return RaiseLuaError("invalid upvalue index");
    bool ok = false;
    TValue v = ReadUpvalueSlot(cl, (int)idx, &ok);
    if (!ok) return RaiseLuaError("invalid upvalue index");
    PushTV(v);
    return 1;
}

int __fastcall fn_debug_getupvalues(void*) {
    TValue* a = Arg(1);
    if (!a || a->tt != TT_FUNCTION) return RaiseLuaError("bad argument #1 to 'getupvalues' (function expected)");
    uint64_t cl = a->val;
    if (rd8(cl + Closure::IsC) != 0) return RaiseLuaError("function has no upvalues");
    int n = rd8(cl + Closure::Nupvalues);
    std::vector<TValue> vals;
    for (int i = 1; i <= n; ++i) {
        bool ok = false;
        TValue v = ReadUpvalueSlot(cl, i, &ok);
        vals.push_back(ok ? v : tvNil());
    }
    if (!PushList(vals)) LRET(tvNil());
    return 1;
}

int __fastcall fn_debug_setupvalue(void*) {
    TValue* a = Arg(1);
    TValue* val = Arg(3);
    if (!a || a->tt != TT_FUNCTION) return RaiseLuaError("bad argument #1 to 'setupvalue' (function expected)");
    if (!val) return RaiseLuaError("bad argument #3 to 'setupvalue' (value expected)");
    uint64_t cl = a->val;
    if (rd8(cl + Closure::IsC) != 0) return RaiseLuaError("function has no upvalues");
    int64_t idx = ArgInteger(2, 0);
    if (idx < 1 || idx > (int64_t)rd8(cl + Closure::Nupvalues)) return RaiseLuaError("invalid upvalue index");
    if (!WriteUpvalueSlot(cl, (int)idx, *val)) return RaiseLuaError("invalid upvalue index");
    if (val->tt == TT_STRING || val->tt == TT_FUNCTION || val->tt == TT_TABLE) {
        std::vector<TValue> rr;
        CallHelper("root_keep", { *val }, rr);
    }
    return 0;
}
