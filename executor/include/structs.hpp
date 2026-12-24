#pragma once
// Structure layouts for version-c1f9d027352b4852 (rbx-offset-dumper).
// Engine offsets come from the runtime/static detectors; Luau VM layouts were
// cross-checked against VM call sites in the decrypted client.
#include <cstdint>
#include <cstddef>

#pragma pack(push, 1)

namespace Structs
{
    struct MsString; struct Instance; struct FakeDataModel; struct DataModel;
    struct ScriptContext; struct TaskScheduler; struct SchedulerJob;
    struct FastFlagsRegistry; struct FastFlagsBucket; struct FastFlagsNode;
    struct FastFlagsDescriptor; struct IdentityTls; struct RobloxExtraSpace;
    struct GlobalState; struct ClassDescriptor; struct PropertyDescriptor;
    struct EventDescriptor; struct Connection; struct SignalSlot; struct ThreadRef;
    struct RenderStepBinding; struct RenderStep; struct MsStdMapNode;
    struct BytecodeInfo; struct Variant; struct ScriptThreadState;
    struct GCObject; struct TValue; struct TString; struct Udata; struct LuaTable;
    struct LuaNode; struct Closure; struct Proto; struct CallInfo; struct lua_State;
    struct LuaStateExtraSpace; struct LuaGlobalState; struct LuaBuffer;
    struct lua_Debug; struct LuaPage; struct LocVar;

    // MSVC std::string layout
    struct MsString {
        char buffer[16]; // +0x0  inline storage
        uint64_t length; // +0x10
        uint64_t capacity; // +0x18
    }; // sizeof = 0x20

    // RBX Instance header
    struct Instance {
        uint8_t _pad0[24]; // 0x0
        void* ClassDescriptor; // +0x18  live-probed
        uint8_t _pad1[64]; // 0x20
        void* Parent; // +0x60  live-probed
        uint8_t _pad2[8]; // 0x68
        void* Children; // +0x70  live-probed
        uint8_t _pad3[320];
    }; // sizeof = 0x1B8

    // FakeDataModel allocation base
    struct FakeDataModel {
        uint8_t _pad0[504]; // 0x0
        void* DataModel; // +0x1F8  live-probed
    }; // sizeof = 0x200

    // RBX DataModel
    struct DataModel {
        uint8_t _pad0[1088]; // 0x0
        void* ScriptContext; // +0x440
        uint8_t _pad1[56]; // 0x448
        uint64_t IsLoaded; // +0x480
        uint8_t _pad2[352]; // 0x488
        uint64_t GameLoaded; // +0x5E8
    }; // sizeof = 0x5F0

    // RBX ScriptContext
    struct ScriptContext {
        uint8_t _pad0[2904]; // 0x0
        uint64_t RequireBypass; // +0xB58
    }; // sizeof = 0xB60

    // TaskScheduler singleton
    struct TaskScheduler {
        uint8_t _pad0[176]; // 0x0
        double FrameTimeSlot; // +0xB0
        uint8_t _pad1[16]; // 0xB8
        void* JobStart; // +0xC8
        void* JobEnd; // +0xD0
        uint8_t _pad2[56];
    }; // sizeof = 0x110

    // TaskScheduler job entry
    struct SchedulerJob {
        uint8_t _pad0[24]; // 0x0
        MsString Name; // +0x18  primary job name
        uint8_t _pad1[192]; // 0x38
        MsString AltName; // +0xF8  alternate layout
    }; // sizeof = 0x118

    // FastFlags hash registry
    struct FastFlagsRegistry {
        uint8_t _pad0[8]; // 0x0
        void* End; // +0x8
        uint8_t _pad1[8]; // 0x10
        FastFlagsBucket* Buckets; // +0x18
        uint8_t _pad2[16]; // 0x20
        uint64_t Mask; // +0x30
        uint8_t _pad3[8];
    }; // sizeof = 0x40

    // bucket; stride 0x10
    struct FastFlagsBucket {
        void* Tail; // +0x0
        void* Head; // +0x8
    }; // sizeof = 0x10

    // hash node
    struct FastFlagsNode {
        uint8_t _pad0[8]; // 0x0
        FastFlagsNode* Next; // +0x8
        MsString Key; // +0x10
        FastFlagsDescriptor* Descriptor; // +0x30
    }; // sizeof = 0x38

    // FFlag entry descriptor
    struct FastFlagsDescriptor {
        uint8_t _pad0[16]; // 0x0
        uint32_t Source; // +0x10
        uint32_t Type; // +0x14  2=text,3=int,4=bool
        uint8_t _pad1[8]; // 0x18
        uint64_t Storage; // +0x20
        uint64_t Cached; // +0x28
    }; // sizeof = 0x30

    // Roblox TLS/identity block
    struct IdentityTls {
        void* Identity; // +0x0
        uint8_t _pad0[24]; // 0x8
        uint64_t Capabilities; // +0x20
        uint64_t EngineCapabilities; // +0x28
        void* Recompute; // +0x30
    }; // sizeof = 0x38

    // thread extra space
    struct RobloxExtraSpace {
        uint8_t _pad0[88]; // 0x0
        void* Identity; // +0x58
        uint8_t _pad1[32]; // 0x60
        uint64_t Capabilities; // +0x80
        uint8_t _pad2[8]; // 0x88
        void* ScriptSource; // +0x90
    }; // sizeof = 0x98

    // engine global state
    struct GlobalState {
        uint32_t Field; // +0x0
        uint8_t _pad0[796]; // 0x4
        uint32_t Stride; // +0x320
        uint8_t _pad1[276]; // 0x324
        uint64_t Base; // +0x438
    }; // sizeof = 0x440

    // reflection class descriptor
    struct ClassDescriptor {
        uint8_t _pad0[8]; // 0x0
        const char* ClassName; // +0x8
        uint8_t _pad1[48];
    }; // sizeof = 0x40

    // reflection property descriptor
    struct PropertyDescriptor {
        uint8_t _pad0[8]; // 0x0
        void* Name; // +0x8
        uint8_t _pad1[8]; // 0x10
        void* GetSlot; // +0x18
        void* SetSlot; // +0x20
        uint8_t _pad2[8]; // 0x28
        uint32_t TypeId; // +0x30
        uint8_t _pad3[60]; // 0x34
        void* TypeInfo; // +0x70
        uint8_t _pad4[60]; // 0x78
        uint32_t BitFlags; // +0xB4
        void* GetSet; // +0xB8
    }; // sizeof = 0xC0

    // event descriptor
    struct EventDescriptor {
        uint8_t _pad0[8]; // 0x0
        void* Name; // +0x8
        uint8_t _pad1[32]; // 0x10
        void* Owner; // +0x30
        uint8_t _pad2[88]; // 0x38
        uint64_t MemberOffset; // +0x90
    }; // sizeof = 0x98

    // RBX signal connection
    struct Connection {
        uint8_t _pad0[4]; // 0x0
        uint32_t Weaks; // +0x4
        void* Invoke; // +0x8
        Connection* Next; // +0x10
        Connection* Prev; // +0x18
        void* Signal; // +0x20
        void* Destroy; // +0x28
        void* Slot; // +0x30
        void* SlotControl; // +0x38
    }; // sizeof = 0x40

    // signal callback slot
    struct SignalSlot {
        uint8_t _pad0[24]; // 0x0
        void* InvokeSlot; // +0x18
        uint64_t Cancelled; // +0x20
        void* Name; // +0x28
        uint8_t _pad1[8]; // 0x30
        void* WaitingThread; // +0x38
        uint8_t _pad2[16]; // 0x40
        uint32_t Kind; // +0x50
        uint8_t _pad3[20]; // 0x54
        void* CallbackRef; // +0x68
        uint8_t _pad4[32]; // 0x70
        void* ThreadRef; // +0x90
        uint8_t _pad5[29]; // 0x98
        bool Once; // +0xB5
        bool Consumed; // +0xB6
        uint8_t _pad6[9];
    }; // sizeof = 0xC0

    // Luau thread reference
    struct ThreadRef {
        uint8_t _pad0[16]; // 0x0
        void* Ref; // +0x10
        void* Control; // +0x18
        uint8_t _pad1[8]; // 0x20
        void* Thread; // +0x28
        uint32_t ThreadRefId; // +0x30
        uint32_t ValueRefId; // +0x34
    }; // sizeof = 0x38

    // render step binding
    struct RenderStepBinding {
        MsString Name; // +0x0
        void* Function; // +0x20
        uint8_t _pad0[40];
    }; // sizeof = 0x50

    // render step
    struct RenderStep {
        uint8_t _pad0[272]; // 0x0
        void* Bindings; // +0x110
    }; // sizeof = 0x118

    // MSVC std::map node
    struct MsStdMapNode {
        MsStdMapNode* Left; // +0x0
        MsStdMapNode* Parent; // +0x8
        MsStdMapNode* Right; // +0x10
        uint8_t _pad0[1]; // 0x18
        bool IsNil; // +0x19
        uint8_t _pad1[6]; // 0x1A
        void* Key; // +0x20
        void* Value; // +0x28
    }; // sizeof = 0x30

    // Script Bytecode container
    struct BytecodeInfo {
        uint8_t _pad0[24]; // 0x0
        void* Pointer; // +0x18
        uint8_t _pad1[8]; // 0x20
        uint64_t Size; // +0x28
    }; // sizeof = 0x30

    // Variant
    struct Variant {
        uint8_t _pad0[8]; // 0x0
        void* Operations; // +0x8
        uint64_t Data; // +0x10
        uint8_t _pad1[56];
    }; // sizeof = 0x50

    // script VM / scheduler thread state
    struct ScriptThreadState {
        uint8_t _pad0[40]; // 0x0
        void* LiveThread; // +0x28
        void* SharedScriptVmState; // +0x30
        uint8_t _pad1[92]; // 0x38
        uint32_t ParentLocked; // +0x94
        uint8_t _pad2[104]; // 0x98
        void* ExecutionOwner; // +0x100
        uint8_t _pad3[16]; // 0x108
        void* VmState; // +0x118
        uint8_t _pad4[16]; // 0x120
        void* ModuleGlobalState; // +0x130
        void* ModuleState; // +0x138
        uint8_t _pad5[32]; // 0x140
        void* ModuleSharedStates; // +0x160
        uint8_t _pad6[16]; // 0x168
        uint64_t Guard; // +0x178
        void* Pool; // +0x180
        uint8_t _pad7[24]; // 0x188
        void* VmOwner; // +0x1A0
        uint8_t _pad8[232]; // 0x1A8
        void* ActorVm; // +0x290
        uint8_t _pad9[136]; // 0x298
        uint32_t PoolStride; // +0x320
        uint8_t _pad10[3052]; // 0x324
        void* Queue; // +0xF10
    }; // sizeof = 0xF18

    enum class LuaType : int
    {
        Nil = 0, Boolean = 1, LightUserdata = 2, Number = 3, Vector = 4,
        String = 5, Table = 6, Function = 7, Userdata = 8, Thread = 9,
        Buffer = 10, Proto = 14
    };

    // Luau GC object header
    struct GCObject {
        GCObject* next; // +0x0
        uint8_t tt; // +0x8
        uint8_t marked; // +0x9
        uint8_t memcat; // +0xA
        uint8_t _pad0[5];
    }; // sizeof = 0x10

    // tagged stack value
    struct TValue {
        uint64_t value; // +0x0
        int32_t extra; // +0x8
        int32_t tt; // +0xC  LuaType
    }; // sizeof = 0x10

    struct TString {
        GCObject gch;       // +0x00 (0x10 bytes)
        uint32_t hash;      // +0x10
        uint32_t length;    // +0x14
        char data[1];       // +0x18 (flexible inline string)
    };

    struct Udata {
        uint32_t gc_flags;  // +0x00
        uint32_t size;      // +0x04
        uintptr_t metatable_rel; // +0x08 (relative-encoded)
        char data[1];       // +0x10 (userdata bytes)
    };

    // Luau Table
    struct LuaTable {
        uint8_t header[6]; // +0x0
        bool is_frozen; // +0x6
        uint8_t _pad0[9]; // 0x7
        uintptr_t metatable; // +0x10
        uint8_t _pad1[8]; // 0x18
        void* node; // +0x20
        void* array; // +0x28
    }; // sizeof = 0x30

    // Luau hash node
    struct LuaNode {
        TValue val; // +0x0
        uint64_t key[2]; // +0x10
    }; // sizeof = 0x20

    // Luau Closure (Lua or C)
    struct Closure {
        uint8_t _pad0[6]; // 0x0
        uint8_t upvalue_count; // +0x6
        uint8_t _pad1[17]; // 0x7
        void* proto; // +0x18
        void* proto_upvalue; // +0x20
        void* c_function; // +0x28
        void* c_function_upvalue; // +0x30
    }; // sizeof = 0x38

    // Luau Proto (function prototype)
    struct Proto {
        uint8_t _pad0[3]; // 0x0
        uint8_t is_vararg; // +0x3
        uint8_t _pad1[3]; // 0x4
        uint8_t numparams; // +0x7
        uint8_t _pad2[16]; // 0x8
        void* protos; // +0x18
        uint8_t _pad3[16]; // 0x20
        uint32_t maxstacksize; // +0x30
        uint8_t _pad4[12]; // 0x34
        void* debugname; // +0x40
        void* constants; // +0x48
        void* code; // +0x50
        void* code_entry; // +0x58
        uint8_t _pad5[16]; // 0x60
        uint64_t capabilities; // +0x70
        uint8_t _pad6[44]; // 0x78
        uint32_t constant_count; // +0xA4
        uint8_t _pad7[40];
    }; // sizeof = 0xD0

    // Luau CallInfo
    struct CallInfo {
        void* base; // +0x0
        void* func; // +0x8
        void* top; // +0x10
        uint8_t _pad0[24];
    }; // sizeof = 0x30

    // Luau lua_State
    struct lua_State {
        uint8_t _pad0[16]; // 0x0
        LuaStateExtraSpace* extra_space; // +0x10
        TValue* top; // +0x18
        LuaGlobalState* global; // +0x20
        uint8_t _pad1[8]; // 0x28
        TValue* base; // +0x30
        uint8_t _pad2[8]; // 0x38
        CallInfo* ci; // +0x40
        uint8_t _pad3[32]; // 0x48
        void* namecall; // +0x68
        LuaTable* gt; // +0x70
        uint8_t _pad4[8]; // 0x78
        CallInfo* base_ci; // +0x80
    }; // sizeof = 0x88

    // Roblox per-thread extra space
    struct LuaStateExtraSpace {
        uint8_t _pad0[88]; // 0x0
        void* identity; // +0x58
        uint8_t _pad1[32]; // 0x60
        uint64_t capabilities; // +0x80
        uint8_t _pad2[8]; // 0x88
        void* script; // +0x90
    }; // sizeof = 0x98

    // Luau global_State
    struct LuaGlobalState {
        uint8_t _pad0[488]; // 0x0
        lua_State* mainthread; // +0x1E8
        uint8_t _pad1[328]; // 0x1F0
        void* type_metatables; // +0x338
        uint8_t _pad2[736]; // 0x340
        void* registry; // +0x620
    }; // sizeof = 0x628

    // Luau buffer
    struct LuaBuffer {
        uint32_t gc_flags; // +0x0
        uint32_t length; // +0x4
        void* data; // +0x8
    }; // sizeof = 0x10

    // lua_Debug
    struct lua_Debug {
        void* userdata; // +0x0
        uint8_t _pad0[1]; // 0x8
        uint8_t isvararg; // +0x9
        uint8_t nparams; // +0xA
        uint8_t _pad1[5]; // 0xB
        int32_t currentline; // +0x10
        uint8_t _pad2[12]; // 0x14
        const char* source; // +0x20
        const char* what; // +0x28
        const char* short_src; // +0x30
        uint8_t _pad3[8]; // 0x38
        char ssbuf[60]; // +0x40
    }; // sizeof = 0x7C

    // Luau allocator page header
    struct LuaPage {
        LuaPage* list_prev; // +0x0
        LuaPage* list_next; // +0x8
        LuaPage* prev; // +0x10
        LuaPage* next; // +0x18
        int32_t page_size; // +0x20
        int32_t block_size; // +0x24
        void* free_list; // +0x28
        int32_t free_next; // +0x30
        uint8_t _pad0[4]; // 0x34
        int32_t busy_blocks; // +0x38
        uint8_t padding; // +0x3C
        uint8_t _pad1[3];
    }; // sizeof = 0x40

    // Luau local variable debug info
    struct LocVar {
        void* name; // +0x0
        int32_t startpc; // +0x8
        int32_t endpc; // +0xC
    }; // sizeof = 0x10

} // namespace Structs

#pragma pack(pop)
