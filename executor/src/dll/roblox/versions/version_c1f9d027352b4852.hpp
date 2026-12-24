// Version profile: Roblox 0.751.0.7511602 / version-c1f9d027352b4852.
// Offsets and signer tables come from offset-dumper/out/version-c1f9d027352b4852.
// NOTE: the external .byfron patch table for this build is incomplete (updated
// Hyperion changed/removed 10 of the 13 old patch patterns, including the remap
// check), so this profile is not the default until that patch scan is finished.
#pragma once
#include <cstdint>

namespace Target {
inline constexpr wchar_t kVersion[] = L"version-c1f9d027352b4852";
inline constexpr wchar_t kRobloxVersion[] = L"0.751.0.7511602";
} // namespace Target

namespace R {
// Engine / VM function RVAs (relative to RobloxPlayerBeta.exe).
inline constexpr uint32_t LuaVMLoad          = 0x200D1B0;
inline constexpr uint32_t LuaResume          = 0x24CCB70;
inline constexpr uint32_t LuaDCallInt        = 0x24C72F0;
inline constexpr uint32_t LuaDGrowstack      = 0x24C1700;
inline constexpr uint32_t LuaSetTop          = 0x24C1C70;
inline constexpr uint32_t LuaPushLStr        = 0x24C2610;
inline constexpr uint32_t LuaHNew            = 0x254ED70;
inline constexpr uint32_t LuaCloneProto      = 0x2551B40;
inline constexpr uint32_t LuaDThrow          = 0x24C7210;
inline constexpr uint32_t LuaLError          = 0x24D0A80;
inline constexpr uint32_t LuaNewUdataTagged  = 0x24C5420;
inline constexpr uint32_t GetCapabilities    = 0x1DECA70;
inline constexpr uint32_t EffectiveCaps      = 0x2009670;
inline constexpr uint32_t DefaultCapsMask    = 0x92CCDA0;
inline constexpr uint32_t FakeDataModel      = 0x940D350;
inline constexpr uint32_t DataModelOff       = 0x1F8;
inline constexpr uint32_t ScriptContextVTable = 0x7566098;
inline constexpr uint32_t OpcodeLookup       = 0x77E8950;
inline constexpr uint64_t BytecodeMagic      = 0xE009325B4A107A52ULL;

// Bytecode signer lookup tables (shifted +0x20 in this build, same contents).
inline constexpr uint32_t SignerConstant     = 0x711A0A0;
inline constexpr uint32_t SignerLinearA      = 0x711A0B0;
inline constexpr uint32_t SignerLinearB      = 0x710A0A0;
inline constexpr uint32_t SignerTable        = 0x6D4A0A0;

// lua_State / CallInfo layout (unchanged in 0.751.0.7511602).
inline constexpr uint32_t L_Top         = 0x18;
inline constexpr uint32_t L_Base        = 0x30;
inline constexpr uint32_t L_Stack       = 0x38;
inline constexpr uint32_t L_Ci          = 0x40;
inline constexpr uint32_t L_Gt          = 0x70;
inline constexpr uint32_t L_BaseCi      = 0x80;
inline constexpr uint32_t L_Extra       = 0x10;
inline constexpr uint32_t L_Status      = 0x03;
inline constexpr uint32_t L_NCCalls     = 0x58;
inline constexpr uint32_t L_BaseCCalls  = 0x5a;
inline constexpr uint32_t Ci_Func       = 0x08;
inline constexpr uint32_t Ci_Size       = 0x30;
inline constexpr uint32_t Scratch_Base  = 0x438;
inline constexpr uint32_t DataModel_GameLoaded = 0x5E8;
inline constexpr uint32_t ChildrenOff   = 0x70;

// RobloxExtraSpace layout (confirmed by new dump schema).
inline constexpr uint32_t Extra_Identity      = 0x58;
inline constexpr uint32_t Extra_Capabilities  = 0x80;
inline constexpr uint64_t FullCapabilities    = 0xFFFFFFFFFFFFFFFFULL;
inline constexpr uint64_t ExecutorCapabilities = FullCapabilities & ~8ULL; // Full minus RobloxScriptCapability
inline constexpr uint64_t ThreadIdentity      = 8;

// Luau object layout (unchanged in 0.751.0.7511602).
inline constexpr uint32_t Closure_Env    = 0x10;
inline constexpr uint32_t Closure_Proto  = 0x18;
inline constexpr uint32_t Closure_CFn    = 0x28;
inline constexpr uint32_t Closure_IsC    = 0x05;
inline constexpr uint32_t Table_Metatable = 0x10;
inline constexpr uint32_t Table_Readonly  = 0x06;
} // namespace R
