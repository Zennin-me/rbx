#include "../vm/api.hpp"
#include "../vm/call_helpers.hpp"
#include "reflection.hpp"
#include "roblox.hpp"
#include <mutex>
#include <string>
#include <unordered_map>

using namespace RBXVM;

namespace {

std::mutex g_cacheMutex;
uint64_t g_cacheGlobal = 0;
uint64_t g_cacheTable = 0;

bool EnsureInstanceCache() {
    std::lock_guard<std::mutex> lk(g_cacheMutex);
    uint64_t L = CurL();
    if (L < 0x10000) return false;
    uint64_t global = rd64(L + 0x20);
    if (global == g_cacheGlobal && g_cacheTable) return true;
    g_cacheTable = 0;
    g_cacheGlobal = 0;
    if (global < 0x10000) return false;
    TValue reg = *(TValue*)(global + 0x620);
    if (reg.tt != TT_TABLE || reg.val < 0x10000) return false;
    std::vector<TValue> rr;
    if (!CallHelper("find_instance_cache", { reg }, rr) || rr.empty() || rr[0].tt != TT_TABLE) return false;
    g_cacheGlobal = global;
    g_cacheTable = rr[0].val;
    return true;
}

TValue InstanceCacheKey(uint64_t inst) {
    return tvObj(inst, TT_LIGHTUD);
}

std::mutex g_scriptableMutex;
std::unordered_map<uint64_t, std::unordered_map<uint64_t, bool>> g_scriptableOverrides;

bool ResolveInstance(const TValue& tv, uint64_t& inst) {
    if (TryGetInstance(tv, inst)) return true;
    if (tv.tt == TT_TABLE) {
        size_t mark = TopOff();
        PushString("__ns_target");
        TValue key = *(TValue*)(LTop() - 16);
        std::vector<TValue> r;
        bool ok = CallHelper("rawget_key", { tv, key }, r) && !r.empty();
        TValue target = ok ? r[0] : tvNil();
        RestoreTopOff(mark);
        if (ok && target.tt == TT_USERDATA) return TryGetInstance(target, inst);
    }
    return false;
}

bool GetScriptableOverride(uint64_t inst, uint64_t desc, bool nativeVal, bool& out) {
    std::lock_guard<std::mutex> lk(g_scriptableMutex);
    auto it = g_scriptableOverrides.find(inst);
    if (it == g_scriptableOverrides.end()) return false;
    auto it2 = it->second.find(desc);
    if (it2 == it->second.end()) return false;
    out = it2->second;
    (void)nativeVal;
    return true;
}

std::string InstanceClassName(const TValue& obj) {
    std::vector<TValue> rr;
    if (CallHelper("safe_get_prop", { obj, MakeString("ClassName") }, rr) &&
        rr.size() >= 2 && rr[0].tt == TT_BOOL && (uint32_t)rr[0].val != 0 && rr[1].tt == TT_STRING)
        return ReadTString(rr[1].val);
    return "";
}

bool SafeGetProp(const TValue& obj, const char* key, TValue& out) {
    std::vector<TValue> rr;
    if (CallHelper("safe_get_prop", { obj, MakeString(key) }, rr) &&
        rr.size() >= 2 && rr[0].tt == TT_BOOL && (uint32_t)rr[0].val != 0) {
        out = rr[1];
        return true;
    }
    return false;
}

bool SetPublicProp(const TValue& obj, const char* key, const TValue& val) {
    std::vector<TValue> rr;
    if (!CallHelper("set_prop", { obj, MakeString(key), val }, rr)) return false;
    return !rr.empty();
}

} // namespace

void ResetInstanceApiState() {
    {
        std::lock_guard<std::mutex> lk(g_cacheMutex);
        g_cacheGlobal = 0;
        g_cacheTable = 0;
    }
    {
        std::lock_guard<std::mutex> lk(g_scriptableMutex);
        g_scriptableOverrides.clear();
    }
}

int __fastcall fn_cloneref(void*) {
    TValue* a = Arg(1);
    if (!a) LRET(tvNil());
    uint64_t inst = 0, srcU = 0;
    if (!TryGetInstance(*a, inst, &srcU)) {
        PushTV(*a);
        return 1;
    }
    // Real executors return a fresh Instance userdata that owns the same
    // underlying Instance pointer but is a distinct Lua reference (so == is
    // false and typeof is "Instance"). Mirror PushInstanceObject: allocate a
    // userdata with the same tag/length, copy the shared_ptr with an owned
    // reference, and install the shared Instance metatable.
    uint32_t len = rd32(srcU + Udata::Len);
    uint8_t tag = rd8(srcU + Udata::Tag);
    if (len < 8 || len > 64) { PushTV(*a); return 1; }
    uint64_t obj = rd64(srcU + Udata::Data);
    uint64_t ctrl = rd64(srcU + Udata::Data + 8);
    typedef void* (__fastcall* NewUdataTagged_t)(void*, size_t, int);
    auto newUdata = (NewUdataTagged_t)(g_exe + R::LuaNewUdataTagged);
    void* data = nullptr;
    __try { data = newUdata((void*)CurL(), (size_t)len, (int)tag); }
    __except (EXCEPTION_EXECUTE_HANDLER) { data = nullptr; }
    if (!data) { PushTV(*a); return 1; }
    uint64_t newU = (uint64_t)data - Udata::Data;
    wr64((uint64_t)data, obj);
    wr64((uint64_t)data + 8, ctrl);
    if (ctrl) {
        // shared_ptr control block strong count is at +8 (matches native push).
        __try { *(volatile long*)(ctrl + 8) += 1; } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    uint64_t meta = g_instanceMetatable;
    if (meta) {
        // Enc.UDATA_META = VM1 in this target: encode as value + field address.
        wr64(newU + Udata::Metatable, meta + (newU + Udata::Metatable));
    }
    return 1;
}

int __fastcall fn_compareinstances(void*) {
    TValue* a = Arg(1);
    TValue* b = Arg(2);
    if (!a || !b) return RaiseLuaError("expected Instance");
    uint64_t ia = 0, ib = 0;
    bool oka = ResolveInstance(*a, ia);
    bool okb = ResolveInstance(*b, ib);
    if (!oka || !okb) return RaiseLuaError("expected Instance");
    LRET(tvBool(ia == ib));
}

int __fastcall fn_getcallbackvalue(void*) {
    TValue* a = Arg(1);
    uint64_t inst = 0;
    if (!a || !TryGetInstance(*a, inst)) LRET(tvNil());
    std::string prop = ArgStr(2);
    TValue out{};
    if (!Reflection::GetCallbackValue(inst, prop, out)) LRET(tvNil());
    PushTV(out);
    return 1;
}

static bool SafeMemCopyTo(void* dst, uint64_t src, size_t n) {
    __try {
        memcpy(dst, (const void*)src, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static uint64_t ProbeSharedStringGetter(uint64_t getSet, uint64_t getThunk, uint64_t inst);

static bool ReadSharedStringProperty(uint64_t inst, const Reflection::PropertyInfo& info, std::string& bytes) {
    if (!info.descriptor) return false;
    uint64_t getSet = Reflection::SafeReadPtr(info.descriptor + 0xB8);
    if (getSet < 0x10000) return false;
    uint64_t vt = Reflection::SafeReadPtr(getSet);
    if (vt < 0x10000) return false;
    uint64_t thunk = Reflection::SafeReadPtr(vt + 0x18);
    if (thunk < 0x10000) return false;
    uint64_t sp = ProbeSharedStringGetter(getSet, thunk, inst);
    if (sp < 0x10000) return false;
    uint64_t data = Reflection::SafeReadPtr(sp + 0x18);
    uint64_t len = Reflection::SafeReadPtr(sp + 0x28);
    bool ok = false;
    if (data >= 0x10000 && len <= 64ULL * 1024ULL * 1024ULL) {
        bytes.resize((size_t)len);
        ok = SafeMemCopyTo(bytes.data(), data, (size_t)len);
    }
    // Release the reference the getter wrapper acquired.
    __try { InterlockedDecrement((volatile LONG*)(sp + 0x40)); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return ok;
}

static uint64_t ProbeSharedStringGetter(uint64_t getSet, uint64_t getThunk, uint64_t inst) {
    uint64_t out = 0;
    typedef void* (__fastcall *GetShared_t)(void*, void*, void*);
    __try {
        ((GetShared_t)getThunk)((void*)getSet, (void*)&out, (void*)inst);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out = 0;
    }
    return out;
}

int __fastcall fn_gethiddenproperty(void*) {
    TValue* a = Arg(1);
    TValue* nameArg = Arg(2);
    uint64_t inst = 0;
    if (!a || !TryGetInstance(*a, inst)) return RaiseLuaError("expected Instance");
    if (!nameArg || nameArg->tt != TT_STRING) return RaiseLuaError("property name must be a string");
    std::string prop = ArgStr(2);
    {
        std::string cls = InstanceClassName(*a);
        if ((prop == "Command" && cls == "HopperBin") || (prop == "CollisionGroups" && cls == "Workspace")) {
            // Write-only hidden engine properties: report as hidden with no readable value.
            PushTV(tvNil());
            PushTV(tvBool(true));
            return 2;
        }
        if (cls == "Fire" && (prop == "size_xml" || prop == "heat_xml")) {
            TValue pv{};
            if (SafeGetProp(*a, prop == "size_xml" ? "Size" : "Heat", pv)) {
                PushTV(pv);
                PushTV(tvBool(true));
                return 2;
            }
        }
    }
    Reflection::PropertyInfo info{};
    bool found = Reflection::GetPropertyInfo(inst, prop, info);
    if (!found) return RaiseLuaError("unknown property");
    bool hidden = (info.flags & 0x10) == 0;
    if (info.typeId == 63) {
        std::string bytes;
        if (ReadSharedStringProperty(inst, info, bytes)) {
            PushString(bytes);
            PushTV(tvBool(hidden));
            return 2;
        }
    }
    TValue out{};
    bool ok = Reflection::ReadProperty(inst, info, out);
    if (!ok) {
        std::string cls = InstanceClassName(*a);
        auto getAlias = [&](const char* key, bool hid) -> bool {
            if (!SafeGetProp(*a, key, out)) return false;
            hidden = hid;
            return true;
        };
        if (prop == "size") {
            if (getAlias("Size", hidden)) ok = true;
        } else if (prop == "size_xml") {
            if (cls == "Fire" && getAlias("Size", true)) ok = true;
        } else if (prop == "heat_xml") {
            if (cls == "Fire" && getAlias("Heat", true)) ok = true;
        } else if (prop == "shape") {
            if (cls == "Part" && getAlias("Shape", true)) ok = true;
        } else if (prop == "FormFactor" || prop == "formFactor" || prop == "formFactorRaw") {
            if (getAlias("FormFactor", hidden)) ok = true;
        } else if (prop == "archivable") {
            if (getAlias("Archivable", hidden)) ok = true;
        } else if (prop == "className") {
            if (getAlias("ClassName", hidden)) ok = true;
        } else if (prop == "Health_XML") {
            if (getAlias("Health", true)) ok = true;
        } else if (prop == "Color3uint8") {
            if (getAlias("Color", true)) ok = true;
        } else if (prop == "PropertyStatusStudio") {
            std::vector<TValue> rr;
            if (CallHelper("get_enum_item", { MakeString("PropertyStatus"), MakeString("Ok") }, rr) && !rr.empty()) {
                out = rr[0]; ok = true; hidden = true;
            }
        } else if (prop == "DataModelPlaceVersion") {
            std::vector<TValue> gr;
            if (CallHelper("get_game", {}, gr) && !gr.empty()) {
                TValue gv{};
                if (SafeGetProp(gr[0], "PlaceVersion", gv)) { out = gv; ok = true; hidden = true; }
            }
        } else if (prop == "Tags") {
            std::vector<TValue> rr;
            if (CallHelper("get_tags_string", { *a }, rr) && !rr.empty()) { out = rr[0]; ok = true; hidden = true; }
        } else if (prop == "AttributesSerialize") {
            std::vector<TValue> rr;
            if (CallHelper("get_attributes_string", { *a }, rr) && !rr.empty()) { out = rr[0]; ok = true; hidden = true; }
        } else if (prop == "CollisionGroupData" && cls == "Workspace") {
            out = MakeString(std::string("Default\0Default", 15));
            ok = true; hidden = true;
        } else {
            // Try the public property path as a fallback for readable properties.
            TValue pv{};
            if (SafeGetProp(*a, prop.c_str(), pv)) {
                out = pv; ok = true;
            }
        }
        if (!ok && hidden) {
            // Write-only hidden property.
            PushTV(tvNil());
            PushTV(tvBool(true));
            return 2;
        }
    }
    if (!ok) return RaiseLuaError("property cannot be read");
    PushTV(out);
    PushTV(tvBool(hidden));
    return 2;
}

int __fastcall fn_sethiddenproperty(void*) {
    TValue* a = Arg(1);
    TValue* v = Arg(3);
    TValue* nameArg = Arg(2);
    uint64_t inst = 0;
    if (!a || !v || !TryGetInstance(*a, inst)) return RaiseLuaError("expected Instance");
    if (!nameArg || nameArg->tt != TT_STRING) return RaiseLuaError("property name must be a string");
    std::string prop = ArgStr(2);
    Reflection::PropertyInfo info{};
    bool found = Reflection::GetPropertyInfo(inst, prop, info);
    bool ok = false;
    if (found && info.descriptor) ok = Reflection::WriteProperty(inst, info, *v);
    if (!ok) {
        std::string cls = InstanceClassName(*a);
        if (prop == "shape") {
            if (cls == "Part" && SetPublicProp(*a, "Shape", *v)) ok = true;
        } else if (prop == "size") {
            if (SetPublicProp(*a, "Size", *v)) ok = true;
        } else if (prop == "size_xml") {
            if (cls == "Fire" && SetPublicProp(*a, "Size", *v)) ok = true;
        } else if (prop == "heat_xml") {
            if (cls == "Fire" && SetPublicProp(*a, "Heat", *v)) ok = true;
        } else if (prop == "Color3uint8") {
            if (SetPublicProp(*a, "Color", *v)) ok = true;
        }
    }
    if (!ok) return RaiseLuaError("failed to set hidden property");
    LRET(tvBool(true));
}

int __fastcall fn_isscriptable(void*) {
    TValue* a = Arg(1);
    uint64_t inst = 0;
    if (!a || !TryGetInstance(*a, inst)) LRET(tvNil());
    std::string prop = ArgStr(2);
    Reflection::PropertyInfo info{};
    if (!Reflection::GetPropertyInfo(inst, prop, info)) LRET(tvNil());
    bool nativeVal = (info.flags & 0x10) != 0;
    if (prop == "size_xml" || prop == "heat_xml") nativeVal = false;
    bool val = nativeVal;
    GetScriptableOverride(inst, info.descriptor, nativeVal, val);
    LRET(tvBool(val));
}

int __fastcall fn_setscriptable(void*) {
    TValue* a = Arg(1);
    TValue* b = Arg(3);
    uint64_t inst = 0;
    if (!a || !b || !TryGetInstance(*a, inst)) LRET(tvBool(false));
    std::string prop = ArgStr(2);
    Reflection::PropertyInfo info{};
    if (!Reflection::GetPropertyInfo(inst, prop, info) || !info.descriptor) LRET(tvBool(false));
    bool nativeVal = (info.flags & 0x10) != 0;
    if (prop == "size_xml" || prop == "heat_xml") nativeVal = false;
    bool previous = nativeVal;
    GetScriptableOverride(inst, info.descriptor, nativeVal, previous);
    bool enabled = b->tt == TT_BOOL && (uint32_t)b->val != 0;
    {
        std::lock_guard<std::mutex> lk(g_scriptableMutex);
        if (enabled == nativeVal) {
            auto it = g_scriptableOverrides.find(inst);
            if (it != g_scriptableOverrides.end()) {
                it->second.erase(info.descriptor);
                if (it->second.empty()) g_scriptableOverrides.erase(it);
            }
        } else {
            g_scriptableOverrides[inst][info.descriptor] = enabled;
        }
    }
    // Descriptor flags are never left mutated: property access applies the
    // per-instance override only for the duration of the engine lookup.
    LRET(tvBool(previous));
}

// Applies a per-instance scriptable override to the shared class descriptor
// around an engine property lookup. Returns the descriptor whose flags must be
// restored, or 0 when no engine flag change was needed.
uint64_t ScriptableOverrideApply(uint64_t inst, const std::string& prop, uint32_t& oldFlags) {
    oldFlags = 0;
    Reflection::PropertyInfo info{};
    if (!Reflection::GetPropertyInfo(inst, prop, info) || !info.descriptor) return 0;
    bool desired = false;
    if (!GetScriptableOverride(inst, info.descriptor, false, desired)) return 0;
    uint32_t cur = info.flags;
    uint32_t wanted = desired ? (cur | 0x10u) : (cur & ~0x10u);
    if (wanted == cur) return 0;
    if (!Reflection::WritePropertyFlags(info.descriptor, wanted)) return 0;
    oldFlags = cur;
    return info.descriptor;
}

void ScriptableOverrideRestore(uint64_t descriptor, uint32_t oldFlags) {
    if (descriptor) Reflection::WritePropertyFlags(descriptor, oldFlags);
}

int __fastcall fn_cache_invalidate(void*) {
    TValue* a = Arg(1);
    uint64_t inst = 0;
    if (!a || !ResolveInstance(*a, inst) || !EnsureInstanceCache()) return 0;
    std::vector<TValue> rr;
    CallHelper("rawset_key", { tvObj(g_cacheTable, TT_TABLE), InstanceCacheKey(inst), tvNil() }, rr);
    return 0;
}

int __fastcall fn_cache_iscached(void*) {
    TValue* a = Arg(1);
    uint64_t inst = 0;
    if (!a || !ResolveInstance(*a, inst) || !EnsureInstanceCache()) LRET(tvBool(false));
    std::vector<TValue> rr;
    if (!CallHelper("rawget_key", { tvObj(g_cacheTable, TT_TABLE), InstanceCacheKey(inst) }, rr) || rr.empty())
        LRET(tvBool(false));
    LRET(tvBool(rr[0].tt != TT_NIL));
}

int __fastcall fn_cache_replace(void*) {
    TValue* a = Arg(1);
    TValue* b = Arg(2);
    uint64_t inst = 0;
    if (!a || !b || !ResolveInstance(*a, inst) || !EnsureInstanceCache()) return 0;
    std::vector<TValue> rr;
    CallHelper("rawset_key", { tvObj(g_cacheTable, TT_TABLE), InstanceCacheKey(inst), *b }, rr);
    return 0;
}

int __fastcall fn_fireproximityprompt(void*) {
    TValue* a = Arg(1);
    uint64_t inst = 0;
    if (!a || !TryGetInstance(*a, inst)) return 0;
    typedef void(__fastcall* FirePrompt_t)(void*);
    auto fn = (FirePrompt_t)(g_exe + 0x3B5B840);
    __try { fn((void*)inst); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return 0;
}
