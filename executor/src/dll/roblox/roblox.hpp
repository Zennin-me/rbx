#pragma once
#include "../vm/lua.hpp"
#include <cstdint>
#include <string>
#include <vector>

// Roblox 0.751 Luau/engine layout helpers (version-43c2aca1168645f1).
namespace RBXVM
{
    enum Enc : int { RAW = 0, VM1 = 1, VM2 = 2, VM3 = 3, VM4 = 4 };

    inline uint64_t DecodeField(Enc e, uint64_t fieldAddr, uint64_t raw) {
        switch (e) {
            case VM1: return raw - fieldAddr;
            case VM2: return fieldAddr - raw;
            case VM3: return raw ^ fieldAddr;
            case VM4: return raw + fieldAddr;
            default: return raw;
        }
    }
    inline uint64_t EncodeField(Enc e, uint64_t fieldAddr, uint64_t value) {
        switch (e) {
            case VM1: return value + fieldAddr;
            case VM2: return fieldAddr - value;
            case VM3: return value ^ fieldAddr;
            case VM4: return value - fieldAddr;
            default: return value;
        }
    }
    inline uint64_t ReadEnc(uint64_t fieldAddr, Enc e) {
        return DecodeField(e, fieldAddr, rd64(fieldAddr));
    }
    inline void WriteEnc(uint64_t fieldAddr, Enc e, uint64_t value) {
        wr64(fieldAddr, EncodeField(e, fieldAddr, value));
    }

    // Closure layout (0.751, verified against dd59 structure notes).
    namespace Closure {
        constexpr uint64_t IsC = 0x05;
        constexpr uint64_t Nupvalues = 0x06;
        constexpr uint64_t Gclist = 0x08;
        constexpr uint64_t Env = 0x10;
        constexpr uint64_t Proto = 0x18;       // Lua closure
        constexpr uint64_t CFunction = 0x28;   // C closure
        constexpr uint64_t LuaUpRefs = 0x20;   // TValue uprefs[1]
        constexpr uint64_t CUpVals = 0x30;     // TValue upvals[1]
    }

    // Proto layout (0.751).
    namespace Proto {
        constexpr uint64_t IsVarArg = 0x03;
        constexpr uint64_t MaxStackSize = 0x04;
        constexpr uint64_t Nups = 0x05;
        constexpr uint64_t NumParams = 0x07;
        constexpr uint64_t IsVarArgWide = 0x07; // unused compatibility alias
        constexpr uint64_t Children = 0x18;       // Proto** p
        constexpr uint64_t DebugName = 0x40;      // VM4
        constexpr uint64_t Constants = 0x48;      // TValue* k
        constexpr uint64_t Code = 0x50;
        constexpr uint64_t CodeEntry = 0x58;
        constexpr uint64_t Source = 0x68;         // VM3
        constexpr uint64_t Userdata = 0x70;       // VM2
        constexpr uint64_t LocVars = 0x78;        // VM1
        constexpr uint64_t TypeInfo = 0x80;       // VM4
        constexpr uint64_t UpValues = 0x88;       // VM1
        constexpr uint64_t DebugInsn = 0x90;      // VM4
        constexpr uint64_t SizeTypeInfo = 0x98;
        constexpr uint64_t SizeLocVars = 0x9C;
        constexpr uint64_t LineDefined = 0xA0;
        constexpr uint64_t SizeK = 0xA4;
        constexpr uint64_t SizeLineInfo = 0xA8;
        constexpr uint64_t BytecodeId = 0xAC;
        constexpr uint64_t SizeCode = 0xB0;
        constexpr uint64_t SizeP = 0xB4;
        constexpr uint64_t SizeUpValues = 0xB8;
        constexpr uint64_t LineGapLog2 = 0xBC;
        constexpr uint64_t Optimized = 0xD0;
        constexpr uint64_t Deoptimized = 0xD8;
    }

    // Luau Table (0.751).
    namespace Table {
        constexpr uint64_t Readonly = 0x06;
        constexpr uint64_t SizeArray = 0x08;
        constexpr uint64_t Metatable = 0x10;
        constexpr uint64_t Node = 0x20;
        constexpr uint64_t Array = 0x28;
    }

    // Luau Udata (0.751).
    namespace Udata {
        constexpr uint64_t Tag = 0x03;
        constexpr uint64_t Len = 0x04;
        constexpr uint64_t Metatable = 0x08; // VM1
        constexpr uint64_t Data = 0x10;
    }

    // UpVal (0.751).
    namespace UpVal {
        constexpr uint64_t ValuePtr = 0x08; // TValue* v
    }

    constexpr int TT_UPVAL = 15;
    constexpr int TT_PROTO = 14;

    inline uint64_t ClosureProto(uint64_t cl) { return rd64(cl + Closure::Proto); }
    inline uint64_t ClosureEnv(uint64_t cl) { return rd64(cl + Closure::Env); }
    inline bool ClosureIsC(uint64_t cl) { return rd8(cl + Closure::IsC) != 0; }
    inline uint8_t ClosureNupvalues(uint64_t cl) { return rd8(cl + Closure::Nupvalues); }

    inline uint64_t ProtoDebugName(uint64_t p) { return ReadEnc(p + Proto::DebugName, VM4); }
    inline uint64_t ProtoSource(uint64_t p) { return ReadEnc(p + Proto::Source, VM3); }
    inline uint64_t ProtoConsts(uint64_t p) { return rd64(p + Proto::Constants); }
    inline uint64_t ProtoCode(uint64_t p) { return rd64(p + Proto::Code); }
    inline uint64_t ProtoChildren(uint64_t p) { return rd64(p + Proto::Children); }
    inline int ProtoSizeK(uint64_t p) { return (int)rd32(p + Proto::SizeK); }
    inline int ProtoSizeP(uint64_t p) { return (int)rd32(p + Proto::SizeP); }
    inline int ProtoSizeCode(uint64_t p) { return (int)rd32(p + Proto::SizeCode); }
    inline int ProtoLineDefined(uint64_t p) { return (int)rd32(p + Proto::LineDefined); }

    // Instance header fields for 0.751.
    namespace Instance {
        constexpr uint64_t ClassDescriptor = 0x18;
        constexpr uint64_t Parent = 0x60;
        constexpr uint64_t Children = 0x70;
        constexpr uint64_t ParentLocked = 0x94;
    }

    struct ProtoClosure {
        uint64_t closure = 0;
        uint64_t proto = 0;
        bool isC = false;
    };

    bool TryGetInstance(const TValue& tv, uint64_t& outInstance, uint64_t* outUdata = nullptr);
    bool GetMetatablePtr(const TValue& tv, uint64_t& outMetatable);
    bool TryGetGame(TValue& out);
    uint64_t GetGameInstance();
    bool PushInstanceFromUdata(uint64_t udata); // pushes using native PushInstance with shared_ptr from udata
    bool PushInstanceFromSharedPtr(const void* sharedPtr);
    bool PushInstanceFromWeakPtr(uint64_t weakPtrAddr); // locks an engine std::weak_ptr<Instance>

    // Returns the closure/proto for a function TValue; for non-Lua closures proto is 0.
    ProtoClosure GetClosureInfo(const TValue& tv);

    // Raw upvalue helpers.
    TValue ReadUpvalueSlot(uint64_t cl, int index1, bool* outOk = nullptr);
    bool WriteUpvalueSlot(uint64_t cl, int index1, const TValue& value);

    void InitRobloxBridge();
} // namespace RBXVM

extern uint64_t g_gameInstance;
extern uint64_t g_instanceMetatable;
extern uint8_t g_instanceTag;
