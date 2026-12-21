#pragma once
#include <cstdint>
#include <string>
#include "../vm/lua.hpp"

namespace Reflection
{
    struct PropertyInfo {
        uintptr_t descriptor = 0;
        uintptr_t typeInfo = 0;
        uint32_t flags = 0;
        uint32_t kind = 0;
        uint32_t typeId = 0;
        uint32_t memberOffset = 0;
    };

    bool SafeRead(uintptr_t addr, void* dst, size_t size);
    uint64_t SafeReadPtr(uintptr_t addr);
    bool ReadNativeStringRaw(uintptr_t addr, char* out, size_t cap, size_t& len);
    std::string ReadNativeString(uintptr_t addr);
    std::string MemberName(uintptr_t descriptor);

    uintptr_t FindMember(uint64_t instance, const std::string& name, int kindFilter = -1, uint32_t* outKind = nullptr);
    bool GetPropertyInfo(uint64_t instance, const std::string& name, PropertyInfo& out);
    bool WritePropertyFlags(uint64_t descriptor, uint32_t flags);
    bool GetCallbackDescriptor(uint64_t instance, const std::string& name, uintptr_t& outDescriptor);
    bool GetCallbackValue(uint64_t instance, const std::string& name, TValue& out);

    // Hidden property access (uses reflection getters/setters).
    bool ReadProperty(uint64_t instance, const PropertyInfo& info, TValue& out);
    bool WriteProperty(uint64_t instance, const PropertyInfo& info, const TValue& value);
}
