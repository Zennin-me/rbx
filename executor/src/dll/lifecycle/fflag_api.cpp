#include "../vm/api.hpp"
#include "../vm/lua.hpp"
#include <Windows.h>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_set>
#include <vector>

namespace {

static uint64_t S64(uint64_t a) { uint64_t v = 0; __try { if (a >= 0x10000) v = rd64(a); } __except (EXCEPTION_EXECUTE_HANDLER) { v = 0; } return v; }
static uint32_t S32(uint64_t a) { uint32_t v = 0; __try { if (a >= 0x10000) v = rd32(a); } __except (EXCEPTION_EXECUTE_HANDLER) { v = 0; } return v; }
static uint8_t S8(uint64_t a) { uint8_t v = 0; __try { if (a >= 0x10000) v = rd8(a); } __except (EXCEPTION_EXECUTE_HANDLER) { v = 0; } return v; }
static bool CopyFromPOD(uint64_t src, void* dst, size_t n) {
    bool ok = false;
    __try { if (src >= 0x10000 && dst) { memcpy(dst, (const void*)src, n); ok = true; } }
    __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
    return ok;
}

const char* TypeNameOf(const TValue* a) {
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

uint64_t FastFlagRegistry() {
    if (!g_exe) return 0;
    uint64_t reg = S64(g_exe + R::FastFlagRegistry);
    return reg >= 0x10000 ? reg : 0;
}

// std::string object base at obj: union { char buf[16]; char* ptr; } at +0,
// length at +0x10, capacity at +0x18 (MSVC std::string ABI).
bool ReadMsString(uint64_t obj, std::string& out) {
    if (obj < 0x10000) return false;
    uint64_t size = S64(obj + 0x10);
    uint64_t cap = S64(obj + 0x18);
    if (size > 4096 || size > cap) return false;
    uint64_t dataPtr = (cap >= 16) ? S64(obj) : obj;
    if (dataPtr < 0x10000) return false;
    std::string s((size_t)size, '\0');
    if (size && !CopyFromPOD(dataPtr, s.data(), (size_t)size)) return false;
    out.swap(s);
    return true;
}

void CollectBucketNodes(uint64_t tail, uint64_t head, std::vector<uint64_t>& nodes) {
    if (tail < 0x10000 && head < 0x10000) return;
    uint64_t pending[64];
    int np = 0;
    std::unordered_set<uint64_t> seen;
    auto push = [&](uint64_t n) {
        if (n < 0x10000 || np >= 64) return;
        if (!seen.insert(n).second) return;
        pending[np++] = n;
    };
    push(tail);
    push(head);
    while (np > 0) {
        uint64_t n = pending[--np];
        std::string key;
        if (!ReadMsString(n + R::FastFlagNodeKey, key) || key.empty()) continue;
        nodes.push_back(n);
        push(S64(n));
        push(S64(n + 8));
    }
}

struct FlagNodeRef {
    uint64_t node = 0;
    uint64_t desc = 0;
    std::string key;
};

struct DescriptorInfo {
    uint64_t vtable = 0;
    uint32_t field10 = 0;
    uint32_t field14 = 0;
    uint8_t field18 = 0;
    uint64_t storage = 0;
};

bool ReadDescriptor(uint64_t desc, DescriptorInfo& info) {
    info = DescriptorInfo{};
    if (desc < 0x10000) return false;
    info.vtable = S64(desc);
    info.field10 = S32(desc + 0x10);
    info.field14 = S32(desc + 0x14);
    info.field18 = S8(desc + 0x18);
    info.storage = S64(desc + 0x20);
    return info.vtable > 0x10000;
}

bool FindFlagNodeRaw(const std::string& name, FlagNodeRef& out) {
    uint64_t reg = FastFlagRegistry();
    if (!reg) return false;
    uint64_t mask = S64(reg + R::FastFlagMask);
    uint64_t buckets = S64(reg + R::FastFlagBuckets);
    if (!buckets || mask > 0x200000) return false;
    std::vector<uint64_t> nodes;
    for (uint64_t i = 0; i <= mask; ++i) {
        uint64_t bucket = buckets + i * R::FastFlagBucketStride;
        uint64_t tail = S64(bucket + R::FastFlagBucketTail);
        uint64_t head = S64(bucket + R::FastFlagBucketHead);
        nodes.clear();
        CollectBucketNodes(tail, head, nodes);
        for (uint64_t node : nodes) {
            std::string key;
            if (ReadMsString(node + R::FastFlagNodeKey, key) && key == name) {
                out.node = node;
                out.desc = S64(node + R::FastFlagNodeDescriptor);
                out.key = key;
                return out.desc >= 0x10000;
            }
        }
    }
    return false;
}

bool WalkFlags(const std::string& needle, std::vector<FlagNodeRef>& found) {
    uint64_t reg = FastFlagRegistry();
    if (!reg) return false;
    uint64_t mask = S64(reg + R::FastFlagMask);
    uint64_t buckets = S64(reg + R::FastFlagBuckets);
    if (!buckets || mask > 0x200000) return false;
    std::vector<uint64_t> nodes;
    for (uint64_t i = 0; i <= mask; ++i) {
        uint64_t bucket = buckets + i * R::FastFlagBucketStride;
        uint64_t tail = S64(bucket + R::FastFlagBucketTail);
        uint64_t head = S64(bucket + R::FastFlagBucketHead);
        nodes.clear();
        CollectBucketNodes(tail, head, nodes);
        for (uint64_t node : nodes) {
            std::string key;
            if (!ReadMsString(node + R::FastFlagNodeKey, key)) continue;
            if (needle.empty() || key.find(needle) != std::string::npos) {
                uint64_t desc = S64(node + R::FastFlagNodeDescriptor);
                if (found.size() < 4096) found.push_back({ node, desc, key });
            }
        }
    }
    return true;
}

using FFlagGetFn = bool(__fastcall*)(void* reg, const std::string* name, std::string* value, bool alsoCheckUnknown);
using SetterFn = bool(__fastcall*)(void* desc, const std::string* value, int source, const std::string* fallback);

bool CallFFlagGetPOD(void* fn, void* reg, const std::string* name, std::string* value) {
    bool ok = false;
    __try { ok = ((FFlagGetFn)fn)(reg, name, value, true); }
    __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
    return ok;
}

bool CallSetterPOD(void* fn, void* desc, const std::string* value, const std::string* fallback) {
    bool ok = false;
    __try { ok = ((SetterFn)fn)(desc, value, 0x7f, fallback); }
    __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
    return ok;
}

bool EngineGetFlag(const std::string& fullName, std::string& value) {
    uint64_t reg = FastFlagRegistry();
    if (!reg || !g_exe) return false;
    std::string out;
    if (!CallFFlagGetPOD((void*)(g_exe + R::FFlagGet), (void*)reg, &fullName, &out)) return false;
    value.swap(out);
    return true;
}

bool ResolveFlagName(const std::string& name, std::string& fullName) {
    if (name.empty()) return false;
    static const char* kPrefixes[] = {
        "FFlag", "DFFlag", "FInt", "DFInt", "FString", "DFString", "FLog", "DFLog", "SFFlag", "SFInt"
    };
    std::string val;
    if (EngineGetFlag(name, val)) { fullName = name; return true; }
    for (const char* p : kPrefixes) {
        std::string candidate = std::string(p) + name;
        if (EngineGetFlag(candidate, val)) { fullName = candidate; return true; }
    }
    FlagNodeRef ref;
    if (FindFlagNodeRaw(name, ref)) { fullName = name; return true; }
    std::vector<FlagNodeRef> found;
    WalkFlags(name, found);
    for (const auto& f : found) {
        if (f.key.size() > name.size() && f.key.compare(f.key.size() - name.size(), name.size(), name) == 0) {
            fullName = f.key;
            return true;
        }
    }
    return false;
}

uint32_t FlagTypeFromDescriptor(const std::string& fullName) {
    FlagNodeRef ref;
    if (!FindFlagNodeRaw(fullName, ref)) return 0;
    DescriptorInfo di;
    if (!ReadDescriptor(ref.desc, di)) return 0;
    return di.field14;
}

const char* FlagTypeName(uint32_t t) {
    if (t == R::FastFlagTypeBool) return "bool";
    if (t == R::FastFlagTypeInt) return "int";
    if (t == R::FastFlagTypeText) return "string";
    return "unknown";
}

// PhantomWare uses DebugRunParallelLuaOnMainThread as a cross-teleport marker:
// it sets the flag before queueing a teleport and checks it on the destination
// server. Enabling the real engine flag makes Phantom Forces' client module
// loader fail on the destination server (ContentInterface/PlayerDataUtils
// require errors), so keep the engine value off and persist the logical value
// in the executor process instead.
std::atomic<int> g_virtualDebugRunParallel{-1};

bool IsDebugRunParallelFlag(const std::string& full) {
    std::string lower;
    lower.reserve(full.size());
    for (unsigned char c : full) lower.push_back((char)std::tolower(c));
    return lower == "debugrunparallelluaonmainthread" ||
           lower == "fflagdebugrunparallelluaonmainthread";
}

bool ForceEngineFlagFalse(const std::string& full) {
    FlagNodeRef ref;
    if (!FindFlagNodeRaw(full, ref)) return false;
    DescriptorInfo di;
    if (!ReadDescriptor(ref.desc, di) || di.vtable < 0x10000) return false;
    void* setter = (void*)S64(di.vtable + 0x20);
    if (!setter) return false;
    std::string value = "False";
    std::string fallback;
    return CallSetterPOD(setter, (void*)ref.desc, &value, &fallback);
}

} // namespace

int __fastcall fn_getfflag(void*) {
    TValue* a = Arg(1);
    if (!a || a->tt != TT_STRING) {
        std::string msg = std::string("invalid argument #1 to 'getfflag' (string expected, got ") + TypeNameOf(a) + ")";
        return RaiseLuaError(msg.c_str());
    }
    std::string name = ReadTString(a->val);
    std::string full, value;
    if (!ResolveFlagName(name, full) || !EngineGetFlag(full, value)) {
        std::string msg = "getfflag: unknown flag \"" + name + "\"";
        return RaiseLuaError(msg.c_str());
    }
    if (IsDebugRunParallelFlag(full)) {
        int logical = g_virtualDebugRunParallel.load(std::memory_order_acquire);
        if (logical >= 0) {
            PushString(logical ? "true" : "false");
            return 1;
        }
    }
    PushString(value);
    return 1;
}

int __fastcall fn_getfflagtype(void*) {
    TValue* a = Arg(1);
    if (!a || a->tt != TT_STRING) {
        std::string msg = std::string("invalid argument #1 to 'getfflagtype' (string expected, got ") + TypeNameOf(a) + ")";
        return RaiseLuaError(msg.c_str());
    }
    std::string name = ReadTString(a->val);
    std::string full;
    if (!ResolveFlagName(name, full)) {
        std::string msg = "getfflagtype: unknown flag \"" + name + "\"";
        return RaiseLuaError(msg.c_str());
    }
    uint32_t t = FlagTypeFromDescriptor(full);
    PushString(FlagTypeName(t));
    return 1;
}

int __fastcall fn_setfflag(void*) {
    TValue* a = Arg(1);
    TValue* v = Arg(2);
    if (!a || a->tt != TT_STRING) {
        std::string msg = std::string("invalid argument #1 to 'setfflag' (string expected, got ") + TypeNameOf(a) + ")";
        return RaiseLuaError(msg.c_str());
    }
    if (!v || (v->tt != TT_BOOL && v->tt != TT_NUMBER && v->tt != TT_STRING)) {
        std::string msg = std::string("invalid argument #2 to 'setfflag' (string, number or boolean expected, got ") + TypeNameOf(v) + ")";
        return RaiseLuaError(msg.c_str());
    }
    std::string name = ReadTString(a->val);
    std::string full;
    if (!ResolveFlagName(name, full)) {
        std::string msg = "setfflag: unknown flag \"" + name + "\"";
        return RaiseLuaError(msg.c_str());
    }
    std::string value;
    if (v->tt == TT_BOOL) {
        value = (uint32_t)v->val ? "True" : "False";
    } else if (v->tt == TT_NUMBER) {
        double d = 0; memcpy(&d, &v->val, 8);
        if (d != d || d > 2147483647.0 || d < -2147483648.0) LRET(tvBool(false));
        char buf[64];
        snprintf(buf, sizeof(buf), "%lld", (long long)d);
        value = buf;
    } else {
        value = ReadTString(v->val);
    }
    if (IsDebugRunParallelFlag(full)) {
        std::string lower;
        lower.reserve(value.size());
        for (unsigned char c : value) lower.push_back((char)std::tolower(c));
        bool on = (lower == "true" || lower == "1");
        g_virtualDebugRunParallel.store(on ? 1 : 0, std::memory_order_release);
        ForceEngineFlagFalse(full);
        LRET(tvBool(true));
    }
    FlagNodeRef ref;
    if (!FindFlagNodeRaw(full, ref)) LRET(tvBool(false));
    DescriptorInfo di;
    if (!ReadDescriptor(ref.desc, di) || di.vtable < 0x10000) LRET(tvBool(false));
    void* setter = (void*)S64(di.vtable + 0x20);
    if (!setter) LRET(tvBool(false));
    std::string fallback;
    bool ok = CallSetterPOD(setter, (void*)ref.desc, &value, &fallback);
    LRET(tvBool(ok));
}
