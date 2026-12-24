//  version-c1f9d027352b4852
//  dumped by rbx-offset-dumper
//  dumped in 7.983s

#pragma once
#include <cstdint>
#include <cstddef>
#include <vector>
#include <initializer_list>
#include <Windows.h>
#include "deff.hpp"

struct lua_State;

#define PROTO_USERDATA_ENC VMValue2
#define PROTO_SOURCE_ENC VMValue3
#define PROTO_TYPEINFO_ENC VMValue4
#define PROTO_DEBUGINSN_ENC VMValue4
#define PROTO_DEBUGNAME_ENC VMValue4
#define PROTO_ABSLINEINFO_ENC VMValue2
#define PROTO_LINEINFO_ENC VMValue2
#define PROTO_LOCVARS_ENC VMValue1
#define PROTO_UPVALUES_ENC VMValue1

#define UDATA_META_ENC VMValue1
#define TSTRING_HASH_ENC VMValue1
#define CLOSURE_CONT_ENC VMValue2
#define LSTATE_STACKSIZE_ENC VMValue3

#define REBASE(Offset) (reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)) + static_cast<uintptr_t>(Offset))

namespace Offsets
{
    const uintptr_t OpcodeLookupTable = REBASE(0x77E8950);

    // F9 developer console print: void Print(int type, const char* fmt, ...)
    const uintptr_t Print = REBASE(0x1DA7660);
    const uintptr_t Printf = Print;
    // Luau print() builtin
    const uintptr_t PrintLua = REBASE(0x25119C0);

    namespace Luau
    {
        const uintptr_t LuaNil = REBASE(0x6C1B2B8);
        const uintptr_t LuaDummy = REBASE(0x6C1B170);
        const uintptr_t LuaO_NilObject = Offsets::Luau::LuaNil;
        const uintptr_t LuaH_DummyNode = Offsets::Luau::LuaDummy;
        const uintptr_t LuauExecute = REBASE(0x24F78E0);
        const uintptr_t LuaDThrow = REBASE(0x0);  // NOT DETECTED
        const uintptr_t LuaVMLoad = REBASE(0x200D1B0);
        const uintptr_t LuaRef = REBASE(0x0);  // NOT DETECTED
        const uintptr_t luaB_print = REBASE(0x25119C0);
        const uintptr_t lua_newstate = REBASE(0x0);  // NOT DETECTED
        const uintptr_t lua_resume = REBASE(0x0);  // NOT DETECTED
        const uintptr_t lua_createtable = REBASE(0x0);  // NOT DETECTED
        const uintptr_t lua_error = REBASE(0x24C5410);
        const uintptr_t luaL_argerrorL = REBASE(0x0);  // NOT DETECTED
        const uintptr_t luaL_error = REBASE(0x24D0A80);
        const uintptr_t luaL_tolstring = REBASE(0x0);  // NOT DETECTED
        constexpr int   OpcodeMultiplierValue = 227;
        inline int      OpcodeMultiplier = OpcodeMultiplierValue;
        const uintptr_t CIProtoFlag = 0x0;
    }

    namespace Task
    {
        const uintptr_t defer = REBASE(0x0);  // NOT DETECTED
        const uintptr_t spawn = REBASE(0x0);  // NOT DETECTED
        const uintptr_t delay = REBASE(0x0);  // NOT DETECTED
        const uintptr_t wait = REBASE(0x0);  // NOT DETECTED
        const uintptr_t cancel = REBASE(0x0);  // NOT DETECTED
    }

    namespace Miscellaneous
    {
        const uintptr_t FakeDatamodelPOINTER = REBASE(0x940D350);
        const uintptr_t DataModel = 0x1F8;
        const uintptr_t ScriptContext = 0x440;
        const uintptr_t GetScriptContext = REBASE(0x0);  // NOT DETECTED
        const uintptr_t GetLuaStateForInstance = REBASE(0x0);  // NOT DETECTED
        const uintptr_t Children = 0x70;
        const uintptr_t Parent = 0x60;
        const uintptr_t GameLoaded = 0x5E8;
        const uintptr_t IsLoaded = 0x480;
        const uintptr_t ScriptContextVTables[3] = { REBASE(0x7566098), 0, 0 };
    }

    namespace Instances
    {
        const uintptr_t PushInstance = REBASE(0x0);  // NOT DETECTED
        const uintptr_t PushInstanceObject = REBASE(0x0);  // NOT DETECTED
    }

    namespace Memory
    {
        const uintptr_t SizeOfClass = REBASE(0x8729C80);
        const uintptr_t ClassForSize = REBASE(0x8729D20);
    }

    namespace TaskScheduler
    {
        const uintptr_t Pointer = REBASE(0x939D9E8);
        const uintptr_t FrameTimeSlot = 0xB0;
        const uintptr_t JobStart = 0xC8;
        const uintptr_t JobEnd = 0xD0;
        const uintptr_t JobEntryStride = 0x10;
        const uintptr_t JobNameOffsets[2] = { 0x18, 0xF8 };
        const uintptr_t JobVtableStepSlot = 0x8;
    }

    namespace Identity
    {
        const uintptr_t IdentityPointer = REBASE(0x8A92708);
        const uintptr_t GetTlsPointer = REBASE(0x8840);
        const uintptr_t GetCapabilities = REBASE(0x1DECA70);
        const uintptr_t TlsIdentity = 0x0;
        const uintptr_t TlsCapabilities = 0x20;
        const uintptr_t TlsRecompute = 0x30;
        const uintptr_t TlsEngineCapabilities = 0x28;
        const uintptr_t ExtraSpaceShared = 0x18;
        const uintptr_t ExtraSpaceIdentity = 0x58;
        const uintptr_t ExtraSpaceCapabilities = 0x80;
        const uintptr_t SharedScriptContext = 0x18;
        const uintptr_t ExtraSpaceSourcePtr = 0x90;
        const uintptr_t ExtraSpaceSourceControl = ExtraSpaceSourcePtr ? ExtraSpaceSourcePtr + 0x8 : 0;
        const uint64_t  RobloxScriptCapability = 8ULL;
        const uint64_t  FullCapabilities = 0xFFFFFFFFFFFFFFFFULL;
        const uint64_t  NamedCapabilities = 0x3FFFFFFFFFFF00ULL;
    }

    namespace GlobalState
    {
        const uintptr_t Base = 0x438;
        const uintptr_t Stride = 0x320;
        const uintptr_t Field = 0x0;
        const int       Count = 2;
        const int       Transform = 3;
    }

    namespace FastFlags
    {
        const uintptr_t Registry = REBASE(0x8B03AD8);
        const uintptr_t RegistryEnd = 0x8;
        const uintptr_t RegistryBuckets = 0x18;
        const uintptr_t RegistryMask = 0x30;
        const uintptr_t NodeNext = 0x8;
        const uintptr_t NodeKey = 0x10;
        const uintptr_t NodeKeyLength = 0x20;
        const uintptr_t NodeKeyCapacity = 0x28;
        const uintptr_t NodeDescriptor = 0x30;
        const uintptr_t DescriptorStorage = 0x20;
        const uintptr_t BucketStride = 0x10;
        const uintptr_t BucketTail = 0x0;
        const uintptr_t BucketHead = 0x8;

        const uintptr_t DescriptorSource = 0x10;
        const uintptr_t DescriptorType = 0x14;
        const uintptr_t DescriptorCached = 0x28;

        const std::uint32_t DescriptorTypeText = 2;
        const std::uint32_t DescriptorTypeInt  = 3;
        const std::uint32_t DescriptorTypeBool = 4;
    }

    namespace Reflection
    {
        const uintptr_t ClassDescriptor = 0x18;
        const uintptr_t ClassName = 0x8;
        const uintptr_t GetProperty = REBASE(0x0);  // NOT DETECTED
        const uintptr_t GetPropertyData = REBASE(0x0);  // NOT DETECTED
        const uintptr_t PropertyName = 0x8;
        const uintptr_t PropertyTypeInfo = 0x70;
        const uintptr_t PropertyGetSet = 0xB8;
        const uintptr_t PropertyBitFlags = 0xB4;
        const int       PropertyScriptableBit = 4;
        const uintptr_t SharedStringFlag = 0;  // NOT DETECTED
        const uintptr_t SharedStringTag = REBASE(0x0);  // NOT DETECTED
        const uintptr_t SharedStringData = 0x10;
        const uintptr_t PropertyAccessorGetSlot = 0x18;
        const uintptr_t PropertyAccessorSetSlot = 0x20;
        const uintptr_t TypeId = 0x30;
        const int       SharedStringTypeId = 63;
        const uintptr_t SharedStringProbeFirst = 0x8;
        const uintptr_t SharedStringProbeLast = 0x60;
    }

    namespace StdString
    {
        const uintptr_t Size = 0x10;
        const uintptr_t Capacity = 0x18;
        const size_t    SmallCapacity = 16;
    }

    namespace Events
    {
        const uintptr_t FindDescriptor = REBASE(0x0);  // NOT DETECTED
        const uintptr_t ClassDescriptorEventMap = 0x210;
        const uintptr_t DescriptorName = 0x8;
        const uintptr_t DescriptorOwner = 0x30;
        const uintptr_t DescriptorMemberOffset = 0x90;
        const uintptr_t ConnectSlot = 0x8;
        const uintptr_t IsScriptableSlot = 0x18;
        const char* const RemoteDescriptorType = ".?AV?$RemoteEventDesc@";
    }

    namespace Callbacks
    {
        const uintptr_t Assign = REBASE(0x0);  // NOT DETECTED
        const uintptr_t DescriptorMemberOffset = 0x88;
        const uintptr_t DescriptorMemberFunction = 0x90;
        const uintptr_t Target = 0x18;
        const uintptr_t FunctorState = 0x0;
        const uintptr_t StateThreadRef = 0x20;
    }

    namespace Connection
    {
        const uintptr_t Invoke = 0x8;
        const uintptr_t Next = 0x10;
        const uintptr_t Prev = 0x18;
        const uintptr_t Signal = 0x20;
        const uintptr_t Destroy = 0x28;
        const uintptr_t Weaks = 0x4;
        const int       PrevFlagMask = 7;
        const int       DestroyFlagBit = 2;
        const uintptr_t Slot = 0x30;
        const uintptr_t SlotControl = 0x38;
        const uintptr_t Size = 0x40;
        const uintptr_t SlotName = 0x28;
        const uintptr_t SlotThreadRef = 0x90;
        const uintptr_t SlotInvokeSlot = 0x18;
        const uintptr_t SlotCancelled = 0x20;
        const uintptr_t SlotOnce = 0xB5;
        const uintptr_t SlotConsumed = 0xB6;
        const uintptr_t SlotWaitingThread = 0x38;
        const uintptr_t SlotKind = 0x50;
        const uintptr_t SlotCallbackRef = 0x68;
        const uint32_t  SlotKindCallback = 1;
    }

    namespace Signals
    {
        const uintptr_t FireTouchInterest = REBASE(0x155F4B0);
        const uintptr_t DisconnectConnect = REBASE(0x0);  // NOT DETECTED
        const uintptr_t IterBegin = REBASE(0x4FA7AE0);
        const uintptr_t IterEnd = REBASE(0x4FA7B60);
        const uintptr_t Connect = REBASE(0x4FA7710);
        const uintptr_t BodyInit = REBASE(0x0);  // NOT DETECTED
        const uintptr_t ConnectionRelease = REBASE(0x4FA7470);
        const uintptr_t ConnectionHead = 0x8;
        const uintptr_t GuardMask = 0x10;
        const uintptr_t IterGuard = 0x14;
        const uintptr_t Weaks = 0x4;
        const uintptr_t IteratorCurrent = 0x8;
        const uintptr_t SlotVtableLua = REBASE(0x7564F20);
        const uintptr_t SlotVtableLuaProtected = REBASE(0x7564EF0);
        const uintptr_t SlotVtableWait = REBASE(0x7564CC0);
    }

    namespace ThreadRef
    {
        const uintptr_t Ref = 0x10;
        const uintptr_t Control = 0x18;
        const uintptr_t Thread = 0x28;
        const uintptr_t ThreadRefId = 0x30;
        const uintptr_t ValueRefId = 0x34;
    }

    namespace RenderStep
    {
        const uintptr_t Bindings = 0x110;
        const uintptr_t BindingSize = 0x50;
        const uintptr_t BindingName = 0x0;
        const uintptr_t BindingFunction = 0x20;
    }

    namespace StdMap
    {
        const uintptr_t Left = 0x0;
        const uintptr_t Parent = 0x8;
        const uintptr_t Right = 0x10;
        const uintptr_t IsNil = 0x19;
        const uintptr_t Key = 0x20;
        const uintptr_t Value = 0x28;
    }

    namespace Requested
    {
        const uintptr_t ClassMemberMap = 0x1E8;
        const uintptr_t ClassMembers = 0x1E8;
        const int       MemberKindCallback = 4;
        const uintptr_t ExecutionOwner = 0x100;
        const uintptr_t ParallelFlag = 0x58D;
        const uintptr_t TypeIdOffset = 0x30;
        const uintptr_t TypeName = 0x8;
        const int       KindInt = 2;
        const int       KindInt64 = 3;
        const int       KindFloat = 4;
        const int       KindDouble = 5;
        const int       KindInstance = 8;
        const uintptr_t DescriptorParameters = 0x60;
        const uintptr_t SourcePublishSlot = 0x18;
        const uintptr_t CallbackAsynchronous = 0x80;
        const uintptr_t CallbackStorage = 0x88;
        const uintptr_t LuaAsyncVtable = REBASE(0x7565068);
        const uintptr_t LuaSyncVtable = REBASE(0x7565100);
        const uintptr_t FunctionManager = 0x18;
        const uintptr_t AsyncWrapperFunction = 0x10;
        const uintptr_t SignalDisconnect = REBASE(0x0);  // NOT DETECTED
        const uintptr_t InsertSignalNode = REBASE(0x4FA7710);
        const uintptr_t ReleaseSignalNode = REBASE(0x4FA7470);
        const uintptr_t SignalTagStorage = REBASE(0x9388830);
        const uintptr_t LockSignal = REBASE(0x0);  // NOT DETECTED
        const uintptr_t UnlockSignal = REBASE(0x0);  // NOT DETECTED
        const uintptr_t ModuleGlobalState = 0x130;
        const uintptr_t ModuleState = 0x138;
        const uintptr_t ModuleSharedStates = 0x160;
        const uintptr_t ScriptContextModules = 0xC0;
        const uintptr_t ParentLocked = 0x94;
        const uintptr_t ParentLockedMask = 0x1;
        const uintptr_t ReadVariant = REBASE(0x0);  // NOT DETECTED
        const uintptr_t PushVariant = REBASE(0x0);  // NOT DETECTED
        const uintptr_t VariantOperations = 0x8;
        const uintptr_t VariantData = 0x10;
        const uintptr_t VariantDestroySlot = 0x10;
        const uintptr_t VariantSize = 0x50;
        const uintptr_t VmOwner = 0x1A0;
        const uintptr_t VmState = 0x118;
        const uintptr_t ActorVm = 0x290;
        const uintptr_t SharedScriptVmState = 0x30;
        const uintptr_t LiveThread = 0x28;
        const uintptr_t Pool = 0x180;
        const uintptr_t PoolStride = 0x320;
        const uintptr_t Guard = 0x178;
        const uintptr_t QueueOffset = 0xF10;
        const uintptr_t CreateThreadRef = REBASE(0x1FCE250);
        const uintptr_t LockThreadRef = REBASE(0xB44EE0);
        const uintptr_t DestroyThreadRef = REBASE(0x1FCE750);
        const uintptr_t QueueParallel = REBASE(0x20F0E80);
        const uintptr_t GetVm = REBASE(0x0);  // NOT DETECTED
    }

    namespace Scripts
    {
        const uintptr_t RequireBypass = 0xB58;
        const uintptr_t LocalScriptByteCode = 0x178;
        const uintptr_t ModuleScriptByteCode = 0x120;
        const uintptr_t LocalScriptProtectedString = 0x170;
        const uintptr_t ModuleScriptProtectedString = 0x118;
        const uintptr_t GetHash = REBASE(0x0);  // NOT DETECTED
    }

    namespace BytecodeOffset
    {
        const uintptr_t Pointer = 0x18;
        const uintptr_t Size = 0x28;
        const uintptr_t SweepFirst = 0x40;
        const uintptr_t SweepLast = 0x400;
        const uintptr_t ChaseFirst = 0x100;
        const uintptr_t ChaseLast = 0x1C0;
        const uintptr_t ChaseStride = 0x40;
    }

    namespace Primitive
    {
        const uintptr_t Part = 0x178;
        const uintptr_t World = 0x200;
        const uintptr_t Owner = 0x48;
        const uintptr_t OwnerBias = 0x10;
        const uintptr_t ProbeFirst = 0x100;
        const uintptr_t ProbeLast = 0x400;
    }

    namespace Flags
    {
        const uintptr_t FireMouseClick = REBASE(0x47306E0);
        const uintptr_t FireRightMouseClick = REBASE(0x4730880);
        const uintptr_t FireProximityPrompt = REBASE(0x0);  // NOT DETECTED
        const uintptr_t FireMouseHoverEnter = REBASE(0x4731C50);
        const uintptr_t FireMouseHoverLeave = REBASE(0x4731DF0);
    }

    namespace Raknet
    {
        inline std::vector<uint8_t> Bytes(size_t n, std::initializer_list<uint8_t> b) { return std::vector<uint8_t>(b.begin(), b.begin() + (n < b.size() ? n : b.size())); }
        const uintptr_t PeTimeStamp           = 0x440639B9;
        const uintptr_t SendRaw = REBASE(0x3230F80);
        const uintptr_t SendStream = REBASE(0x3231250);
        const uintptr_t SendShared = REBASE(0x32314C0);
        const uintptr_t ReceivePop = REBASE(0x3231700);
        const uintptr_t SerializePing = REBASE(0x4E32CE0);
        const uintptr_t UseRbxTransportClient = REBASE(0x86F2598);
        const uintptr_t TransportRegistration = 0;  // NOT DETECTED
        const uintptr_t AbstractStreamData = 0x8;
        const uintptr_t AbstractStreamSize = 0x10;
        const uintptr_t PacketLength = 0x30;
        const uintptr_t PacketData = 0x38;
        const size_t    AddressSize           = 48;
        const std::vector<uint8_t> SerializeEntry = Bytes(22, { 72, 137, 84, 36, 16, 72, 137, 76, 36, 8, 85, 83, 86, 87, 65, 84, 65, 85, 65, 86, 65, 87 });
        const std::vector<uint8_t> RawEntry       = Bytes(17, { 64, 83, 85, 87, 65, 84, 65, 86, 65, 87, 72, 129, 236, 184, 0, 0, 0 });
        const std::vector<uint8_t> StreamEntry    = Bytes(17, { 64, 83, 65, 84, 65, 85, 65, 86, 65, 87, 72, 129, 236, 192, 0, 0, 0 });
        const std::vector<uint8_t> SharedEntry    = Bytes(18, { 64, 83, 86, 65, 84, 65, 85, 65, 86, 65, 87, 72, 129, 236, 184, 0, 0, 0 });
        const std::vector<uint8_t> ReceiveEntry   = Bytes(22, { 64, 83, 86, 72, 131, 236, 56, 72, 137, 124, 36, 104, 72, 141, 177, 32, 8, 0, 0, 72, 139, 249 });
    }

    namespace Guards
    {
        const uintptr_t FreeBlockFault = REBASE(0x254CC12);
        const uintptr_t FreeBlockFrame = 0x38;
        const uintptr_t VmDefaultCaseA = REBASE(0x2510F3F);
        const uintptr_t VmDefaultCaseB = REBASE(0x250426B);
        const uint8_t   VmStateRegA    = 12;
        const uint8_t   VmPcRegA       = 15;
        const uint8_t   VmStateRegB    = 12;
        const uint8_t   VmPcRegB       = 15;
        const uintptr_t ResumeSite = REBASE(0x20EB8DB);
        const uintptr_t ResumeSkip = REBASE(0x20EB97D);
        const uintptr_t ResumeContinue = REBASE(0x20EB8E2);
        const size_t    ResumeCmpSize  = 7;
        const std::vector<uint8_t> VmDefaultCaseBytes = { 0xB9, 0x25, 0x00, 0x00, 0x00, 0xCD, 0x29 };
        const std::vector<uint8_t> ResumeCheckBytes   = { 0x80, 0xB8, 0xA0, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x85 };
    }
}

namespace Roblox
{
    using luaD_throw = void(__fastcall*)(lua_State*, int);
    inline luaD_throw LuaD_Throw = reinterpret_cast<luaD_throw>(Offsets::Luau::LuaDThrow);

    inline void Luau_Execute(lua_State* L)
    {
        using Luau_Execute_t = void(__fastcall*)(lua_State*);
        reinterpret_cast<Luau_Execute_t>(Offsets::Luau::LuauExecute)(L);
    }

    using luavmload = int(__fastcall*)(lua_State*, void* bytecodeString, const char* chunkName, int env);
    inline luavmload LuaVMLoad = reinterpret_cast<luavmload>(Offsets::Luau::LuaVMLoad);

    using scriptgethash = void*(__fastcall*)(void* script, void* outString);
    inline scriptgethash ScriptGetHash = reinterpret_cast<scriptgethash>(Offsets::Scripts::GetHash);

    using firetouchinterest = void(__fastcall*)(void* world, void* primitiveA, void* primitiveB, uint8_t flag, bool begin);
    inline firetouchinterest FireTouchInterest = reinterpret_cast<firetouchinterest>(Offsets::Signals::FireTouchInterest);

    using fireclickdetector = void(__fastcall*)(void* clickDetector, float distance, void* player);
    inline fireclickdetector FireClickDetector = reinterpret_cast<fireclickdetector>(Offsets::Flags::FireMouseClick);
    inline fireclickdetector FireRightClickDetector = reinterpret_cast<fireclickdetector>(Offsets::Flags::FireRightMouseClick);

    using fireproximityprompt = void(__fastcall*)(void* proximityPrompt);
    inline fireproximityprompt FireProximityPrompt = reinterpret_cast<fireproximityprompt>(Offsets::Flags::FireProximityPrompt);

    using firemousehover = void(__fastcall*)(void* clickDetector, void* playerRef);
    inline firemousehover FireMouseHoverEnter = reinterpret_cast<firemousehover>(Offsets::Flags::FireMouseHoverEnter);
    inline firemousehover FireMouseHoverLeave = reinterpret_cast<firemousehover>(Offsets::Flags::FireMouseHoverLeave);

    using findeventdescriptor = void*(__fastcall*)(void* classDescriptor, const void* eventName);
    inline findeventdescriptor FindEventDescriptor = reinterpret_cast<findeventdescriptor>(Offsets::Events::FindDescriptor);

    using luaref = int(__fastcall*)(lua_State*, int index);
    inline luaref LuaRef = reinterpret_cast<luaref>(Offsets::Luau::LuaRef);

    using getcapabilities = uint64_t(__fastcall*)(const int* identity);
    inline getcapabilities GetCapabilities = reinterpret_cast<getcapabilities>(Offsets::Identity::GetCapabilities);

    using rbx_print = void(__fastcall*)(int type, const char* fmt, ...);
    inline rbx_print Print = reinterpret_cast<rbx_print>(Offsets::Print);
    inline rbx_print Printf = Print;
    using luaB_print_t = int(__fastcall*)(lua_State* L);
    inline luaB_print_t LuaB_Print = reinterpret_cast<luaB_print_t>(Offsets::Luau::luaB_print);

    using get_lua_state_for_instance_t = lua_State*(__fastcall*)(void* instance, void* outA, void* outB);
    inline get_lua_state_for_instance_t GetLuaStateForInstance = reinterpret_cast<get_lua_state_for_instance_t>(Offsets::Miscellaneous::GetLuaStateForInstance);
}
