// Version profile: Roblox 0.751.0.7511594 / version-43c2aca1168645f1.
// Known-good default target for the external remap/injection pipeline.
#pragma once
#include <cstdint>

namespace Target {
inline constexpr wchar_t kVersion[] = L"version-43c2aca1168645f1";
inline constexpr wchar_t kRobloxVersion[] = L"0.751.0.7511594";
} // namespace Target

namespace R {
// Engine / VM function RVAs (relative to RobloxPlayerBeta.exe).
inline constexpr uint32_t LuaVMLoad          = 0x200D170;
inline constexpr uint32_t LuaResume          = 0x24CCB30;
inline constexpr uint32_t LuaDCallInt        = 0x24C72B0;
inline constexpr uint32_t LuaDGrowstack      = 0x24C16C0;
inline constexpr uint32_t LuaSetTop          = 0x24C1C30;
inline constexpr uint32_t LuaPushLStr        = 0x24C25D0;
inline constexpr uint32_t LuaHNew            = 0x254ED30;
inline constexpr uint32_t LuaCloneProto      = 0x2551B00;
inline constexpr uint32_t LuaDThrow          = 0x24C71D0;
inline constexpr uint32_t LuaLError          = 0x24D0A40;
inline constexpr uint32_t LuaNewUdataTagged  = 0x24C53E0;
inline constexpr uint32_t GetCapabilities    = 0x1DECA30;
inline constexpr uint32_t EffectiveCaps      = 0x2009630;
inline constexpr uint32_t DefaultCapsMask    = 0x92CCCA0;
inline constexpr uint32_t FakeDataModel      = 0x940D250;
inline constexpr uint32_t DataModelOff       = 0x1F8;
inline constexpr uint32_t ScriptContextVTable = 0x7566088;
inline constexpr uint32_t OpcodeLookup       = 0x77E8940;
inline constexpr uint32_t FireTouchInterest  = 0x155F470;
inline constexpr uint64_t BytecodeMagic      = 0xE009325B4A107A52ULL;

// Bytecode signer lookup-table RVAs.
inline constexpr uint32_t SignerConstant     = 0x711A080;
inline constexpr uint32_t SignerLinearA      = 0x711A090;
inline constexpr uint32_t SignerLinearB      = 0x710A080;
inline constexpr uint32_t SignerTable        = 0x6D4A080;

// lua_State / CallInfo layout (0.751).
inline constexpr uint32_t L_Top         = 0x18;
inline constexpr uint32_t L_Base        = 0x30;
inline constexpr uint32_t L_Stack       = 0x38;
inline constexpr uint32_t L_Ci          = 0x40;
inline constexpr uint32_t L_Gt          = 0x70;
inline constexpr uint32_t L_BaseCi      = 0x80;
inline constexpr uint32_t L_Extra       = 0x10; // RobloxExtraSpace*
inline constexpr uint32_t L_Status      = 0x03;
inline constexpr uint32_t L_NCCalls     = 0x58;
inline constexpr uint32_t L_BaseCCalls  = 0x5a;
inline constexpr uint32_t Ci_Func       = 0x08;
inline constexpr uint32_t Ci_Size       = 0x30;
inline constexpr uint32_t Scratch_Base  = 0x438; // ScriptContext -> root global state slot 0
inline constexpr uint32_t DataModel_GameLoaded = 0x5E8;
inline constexpr uint32_t ChildrenOff   = 0x70;

// RobloxExtraSpace layout (0.751).
inline constexpr uint32_t Extra_Identity      = 0x58;
inline constexpr uint32_t Extra_Capabilities  = 0x80;
inline constexpr uint64_t FullCapabilities    = 0xFFFFFFFFFFFFFFFFULL;
inline constexpr uint64_t ExecutorCapabilities = FullCapabilities & ~8ULL; // Full minus RobloxScriptCapability
inline constexpr uint64_t ThreadIdentity      = 8;

// Luau object layout (0.751).
inline constexpr uint32_t Closure_Env    = 0x10;
inline constexpr uint32_t Closure_Proto  = 0x18;
inline constexpr uint32_t Closure_CFn    = 0x28;
inline constexpr uint32_t Closure_IsC    = 0x05;
inline constexpr uint32_t Table_Metatable = 0x10;
inline constexpr uint32_t Table_Readonly  = 0x06;
} // namespace R
