#include "reflection.hpp"
#include "../vm/call_helpers.hpp"
#include "roblox.hpp"
#include "../logging/logging.hpp"
#include <cstring>
#include <vector>

using namespace RBXVM;

namespace Reflection
{
    bool SafeRead(uintptr_t addr, void* dst, size_t size) {
        if (!addr || size > 0x10000) return false;
        __try {
            memcpy(dst, (const void*)addr, size);
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }
    uint64_t SafeReadPtr(uintptr_t addr) {
        uint64_t v = 0;
        if (!SafeRead(addr, &v, sizeof(v))) return 0;
        return v;
    }

    bool ReadNativeStringRaw(uintptr_t addr, char* out, size_t cap, size_t& len) {
        if (!addr || cap < 2) return false;
        __try {
            const uint64_t length = *(const uint64_t*)(addr + 0x10);
            const uint64_t capacity = *(const uint64_t*)(addr + 0x18);
            if (length > 4096 || length > capacity) return false;
            const char* data = (const char*)addr;
            if (capacity >= 16) data = *(const char* const*)addr;
            if (!data) return false;
            size_t n = (size_t)length;
            if (n >= cap) n = cap - 1;
            if (n) memcpy(out, data, n);
            out[n] = 0;
            len = n;
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    std::string ReadNativeString(uintptr_t addr) {
        char buf[512];
        size_t len = 0;
        if (!ReadNativeStringRaw(addr, buf, sizeof(buf), len)) return "";
        return std::string(buf, len);
    }

    std::string MemberName(uintptr_t descriptor) {
        if (!descriptor) return "";
        uintptr_t nameObj = SafeReadPtr(descriptor + 0x8);
        if (!nameObj) return "";
        return ReadNativeString(nameObj);
    }

    struct MemberMap {
        uint32_t count;
        uint32_t capacity;
        uint32_t mask;
        uint32_t shift;
        uintptr_t hashes;
        uintptr_t buckets;
        uintptr_t entries;
    };
    static_assert(sizeof(MemberMap) == 0x28, "MemberMap layout");

    uintptr_t FindMember(uint64_t instance, const std::string& name, int kindFilter, uint32_t* outKind) {
        if (outKind) *outKind = 0;
        uint64_t cls = SafeReadPtr(instance + Instance::ClassDescriptor);
        if (!cls) return 0;
        MemberMap map{};
        if (!SafeRead(cls + 0x1E8, &map, sizeof(map))) return 0;
        if (map.count > 65536 || !map.entries) return 0;
        (void)kindFilter; // member kind is stored at member+0x18 low dword for some classes
        for (uint32_t i = 0; i < map.count; ++i) {
            uint64_t member = SafeReadPtr(map.entries + (uint64_t)i * 16);
            if (!member) continue;
            if (MemberName(member) == name) {
                if (outKind) *outKind = (uint32_t)SafeReadPtr(member + 0x18);
                return member;
            }
        }
        return 0;
    }

    bool GetPropertyInfo(uint64_t instance, const std::string& name, PropertyInfo& out) {
        uint32_t kind = 0;
        uintptr_t desc = FindMember(instance, name, 0, &kind);
        if (!desc) desc = FindMember(instance, name, -1, &kind);
        if (!desc) return false;
        out.descriptor = desc;
        out.kind = kind;
        out.typeInfo = SafeReadPtr(desc + 0x70);
        out.flags = 0;
        SafeRead(desc + 0xB4, &out.flags, sizeof(out.flags));
        out.typeId = out.typeInfo ? (uint32_t)SafeReadPtr(out.typeInfo + 0x30) : 0;
        return true;
    }

    bool WritePropertyFlags(uint64_t descriptor, uint32_t flags) {
        if (!descriptor) return false;
        __try {
            *(volatile uint32_t*)(descriptor + 0xB4) = flags;
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    bool GetCallbackDescriptor(uint64_t instance, const std::string& name, uintptr_t& outDescriptor) {
        uint32_t kind = 0;
        uintptr_t desc = FindMember(instance, name, 4, &kind);
        if (!desc) return false;
        outDescriptor = desc;
        return true;
    }

    struct CallbackStorage {
        uintptr_t Buffer[7];
        uintptr_t Implementation;
    };

    bool ReadRegistryRef(int ref, TValue& out) {
        if (ref <= 0) return false;
        uint64_t L = CurL();
        uint64_t global = SafeReadPtr(L + 0x20);
        if (!global) return false;
        // global_State.registry is a TValue at +0x620 (table pointer in .val)
        TValue registry{};
        if (!SafeRead(global + 0x620, &registry, sizeof(registry))) return false;
        if (registry.tt != TT_TABLE || registry.val < 0x10000) return false;
        std::vector<TValue> rr;
        if (!CallHelper("rawget_key", { registry, tvNum((double)ref) }, rr) || rr.empty()) return false;
        out = rr[0];
        return out.tt != TT_NIL;
    }

    bool GetCallbackValue(uint64_t instance, const std::string& name, TValue& out) {
        uintptr_t desc = 0;
        if (!GetCallbackDescriptor(instance, name, desc)) return false;
        uint8_t async = 0;
        if (!SafeRead(desc + R::CallbackAsynchronous, &async, 1)) return false;
        int32_t member = 0;
        if (async) {
            if (!SafeRead(desc + R::CallbackStorage, &member, 4)) return false;
        } else {
            uintptr_t setter = SafeReadPtr(desc + R::CallbackStorage);
            if (!setter || !SafeRead(setter + 8, &member, 4)) return false;
        }
        if (member <= 0 || member > 1048576) return false;
        uintptr_t storageAddr = instance + (uint64_t)member;

        // 0.751 callback storage wraps a type-erased function object. Follow the
        // outer wrapper -> Lua callback wrapper -> captured LiveReference, whose
        // packed registry references point at the callback Lua closure.
        uintptr_t outer = SafeReadPtr(storageAddr);
        if (outer > 0x10000) {
            uintptr_t wrapper = SafeReadPtr(outer + 0x10);
            if (wrapper > 0x10000) {
                uintptr_t vf = SafeReadPtr(wrapper + 0x18);
                uintptr_t vt = vf & ~(uintptr_t)7;
                uintptr_t asyncVt = g_exe + R::LuaAsyncVtable;
                uintptr_t syncVt = g_exe + R::LuaSyncVtable;
                if (vt == asyncVt || vt == syncVt) {
                    uintptr_t buf = SafeReadPtr(wrapper);
                    uintptr_t live = buf > 0x10000 ? SafeReadPtr(buf + 0x10) : 0;
                    if (live > 0x10000) {
                        uint64_t packed = SafeReadPtr(live + 0x30);
                        int valueRef = (int)(uint32_t)(packed >> 32);
                        if (valueRef > 0 && ReadRegistryRef(valueRef, out)) return true;
                    }
                }
            }
        }

        // Legacy layout fallback: CallbackStorage with Implementation at +0x38.
        CallbackStorage storage{};
        if (!SafeRead(storageAddr, &storage, sizeof(storage))) return false;
        if (!storage.Implementation) return false;
        uintptr_t cb = 0, vtable = 0;
        if (!SafeRead(storage.Implementation + 8 * (async ? 3 : 1), &cb, 8)) return false;
        if (!cb) return false;
        vtable = SafeReadPtr(storage.Implementation);
        uintptr_t refObj = 0;
        uint64_t LuaAsyncVtable = g_exe + R::LuaAsyncVtable;
        uint64_t LuaSyncVtable = g_exe + R::LuaSyncVtable;
        if (async && vtable == LuaAsyncVtable) refObj = storage.Implementation + 8;
        else if (!async && vtable == LuaSyncVtable) SafeRead(storage.Implementation + 8, &refObj, 8);
        if (!refObj) return false;
        uintptr_t live = SafeReadPtr(refObj + 0x10);
        if (!live) return false;
        int valueRef = 0;
        if (!SafeRead(live + 0x34, &valueRef, 4)) return false;
        return ReadRegistryRef(valueRef, out);
    }

    static bool ReadVariantToLua(void* variant, TValue& out) {
        using PushVariant_t = int(__fastcall*)(void* variant, void* L);
        auto pushVariant = (PushVariant_t)(g_exe + 0x1F6EA90);
        uint64_t L = CurL();
        uint64_t before = rd64(L + R::L_Top);
        __try { pushVariant(variant, (void*)L); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        uint64_t after = rd64(L + R::L_Top);
        if (after >= before + 16) {
            out = *(TValue*)(after - 16);
            wr64(L + R::L_Top, before);
            return true;
        }
        return false;
    }

    static bool CallFloatGetter(uintptr_t thunk, uintptr_t getSet, uint64_t instance, float& out) {
        typedef float(__fastcall* GetFloat_t)(void* accessor, void* instance);
        __try { out = ((GetFloat_t)thunk)((void*)getSet, (void*)instance); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        return true;
    }

    static bool CallFloatSetter(uintptr_t thunk, uintptr_t getSet, uint64_t instance, float value) {
        typedef void(__fastcall* SetFloat_t)(void* accessor, void* instance, void* valuePtr);
        __try { ((SetFloat_t)thunk)((void*)getSet, (void*)instance, &value); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        return true;
    }

    static bool CallVector3Getter(uintptr_t thunk, uintptr_t getSet, uint64_t instance, float& x, float& y, float& z) {
        alignas(16) uint8_t vec[0x20] = {};
        typedef void* (__fastcall* GetVec_t)(void* accessor, void* out, void* instance);
        uint64_t ret = 0;
        __try { ret = (uint64_t)((GetVec_t)thunk)((void*)getSet, vec, (void*)instance); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        const uint8_t* src = vec;
        if (ret > 0x10000 && ret != (uint64_t)(uintptr_t)vec) {
            // Some thunks return a separate output pointer in RAX.
            if (!SafeRead((uintptr_t)ret, vec, 0x10)) return false;
            src = vec;
        }
        memcpy(&x, src + 0, 4);
        memcpy(&y, src + 4, 4);
        memcpy(&z, src + 8, 4);
        return true;
    }

    bool ReadProperty(uint64_t instance, const PropertyInfo& info, TValue& out) {
        if (!info.descriptor) return false;
        uintptr_t getSet = SafeReadPtr(info.descriptor + 0xB8);
        if (!getSet) return false;
        uintptr_t vtable = SafeReadPtr(getSet);
        if (!vtable) return false;
        uintptr_t getThunk = SafeReadPtr(vtable + 0x18); // typed getter thunk
        if (!getThunk) return false;

        // The getter thunk ABI depends on the property type. Never call an
        // unknown/aggregate thunk with the wrong argument convention; doing so
        // can write a result through a garbage pointer and corrupt the client.
        if (info.typeId == 4) {
            // float/number property: getter(accessor, instance) -> XMM0.
            float f = 0.0f;
            if (!CallFloatGetter(getThunk, getSet, instance, f)) return false;
            out = tvNum((double)f);
            return true;
        }
        if (info.typeId == 12) {
            // Vector3 property: getter(accessor, out, instance).
            float x = 0, y = 0, z = 0;
            if (!CallVector3Getter(getThunk, getSet, instance, x, y, z)) return false;
            std::vector<TValue> rr;
            if (CallHelper("make_vector", { tvNum((double)x), tvNum((double)y), tvNum((double)z) }, rr) && !rr.empty()) {
                out = rr[0];
                return true;
            }
            return false;
        }
        return false;
    }

    bool WriteProperty(uint64_t instance, const PropertyInfo& info, const TValue& value) {
        if (!info.descriptor) return false;
        uintptr_t getSet = SafeReadPtr(info.descriptor + 0xB8);
        if (!getSet) return false;
        uintptr_t vtable = SafeReadPtr(getSet);
        if (!vtable) return false;
        uintptr_t setThunk = SafeReadPtr(vtable + 0x20); // typed setter thunk
        if (!setThunk || info.typeId != 4 || value.tt != TT_NUMBER) return false;
        double d = 0;
        memcpy(&d, &value.val, 8);
        float f = (float)d;
        return CallFloatSetter(setThunk, getSet, instance, f);
    }
}
