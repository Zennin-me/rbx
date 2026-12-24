#include "offset_scanner.hpp"

#include "core/disasm.hpp"
#include "self_discovery.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace rbx {

namespace {

using u8 = uint8_t;
using u32 = uint32_t;
using u64 = uint64_t;

std::string K(std::string_view ns, std::string_view name) {
    std::string key;
    key.reserve(ns.size() + 1 + name.size());
    key.append(ns);
    key.push_back('.');
    key.append(name);
    return key;
}

std::string hex_val(u64 v) {
    std::ostringstream oss;
    oss << "0x" << std::uppercase << std::hex << v;
    return oss.str();
}

bool printable(const std::string& s) {
    if (s.empty()) return false;
    for (unsigned char c : s) {
        if (c < 0x20 || c >= 0x7F) return false;
    }
    return true;
}

u64 read_u64(const u8* p) {
    u64 v = 0;
    std::memcpy(&v, p, 8);
    return v;
}

u32 read_u32(const u8* p) {
    u32 v = 0;
    std::memcpy(&v, p, 4);
    return v;
}

bool canonical_ptr(u64 p) { return p >= 0x10000ULL && p < 0x7FFFFFFFFFFFULL; }

std::vector<u32> find_exact_bytes(const FlatImage& img, const SectionInfo* sec,
                                  const std::vector<u8>& pat, size_t max_hits = 8) {
    std::vector<u32> hits;
    if (!sec || pat.empty()) return hits;
    const u64 lo = sec->va;
    const u64 hi = std::min<u64>(static_cast<u64>(sec->va) + sec->vsize, img.bytes.size());
    if (lo >= hi || hi - lo < pat.size()) return hits;
    for (u64 p = lo; p + pat.size() <= hi; ++p) {
        if (img.bytes[static_cast<size_t>(p)] != pat[0]) continue;
        if (std::memcmp(img.bytes.data() + p, pat.data(), pat.size()) == 0) {
            hits.push_back(static_cast<u32>(p));
            if (hits.size() >= max_hits) break;
        }
    }
    return hits;
}

// ---------------------------------------------------------------------------
// Layout schema defaults (stable structure/ABI offsets). Runtime detectors
// override these whenever they can verify a value against the live process.
// ---------------------------------------------------------------------------
void prefill_layout_schema(OffsetsResult& o, u32 timestamp) {
    auto S = [&](const char* key, u64 value) {
        if (!o.has(key)) o.set(key, value, "schema");
    };

    // Luau VM encryption slot macros (VMValue1..VMValue4).
    S("Enc.PROTO_USERDATA", 2);
    S("Enc.PROTO_SOURCE", 3);
    S("Enc.PROTO_TYPEINFO", 4);
    S("Enc.PROTO_DEBUGINSN", 4);
    S("Enc.PROTO_DEBUGNAME", 4);
    S("Enc.PROTO_ABSLINEINFO", 2);
    S("Enc.PROTO_LINEINFO", 2);
    S("Enc.PROTO_LOCVARS", 1);
    S("Enc.PROTO_UPVALUES", 1);
    S("Enc.UDATA_META", 1);
    S("Enc.TSTRING_HASH", 1);
    S("Enc.CLOSURE_CONT", 2);
    S("Enc.LSTATE_STACKSIZE", 3);
    S("Luau.OpcodeMultiplierValue", 227);
    S("Luau.CIProtoFlag", 0);

    // Lua/lua_State/Closure/Table ABI offsets consumed by the executor profile.
    S("Luau.L_Extra", 0x10);
    S("Luau.L_Top", 0x18);
    S("Luau.L_Base", 0x30);
    S("Luau.L_Stack", 0x38);
    S("Luau.L_Ci", 0x40);
    S("Luau.L_Gt", 0x70);
    S("Luau.L_BaseCi", 0x80);
    S("Luau.L_Status", 0x03);
    S("Luau.L_NCCalls", 0x58);
    S("Luau.L_BaseCCalls", 0x5A);
    S("Luau.Ci_Func", 0x08);
    S("Luau.Ci_Size", 0x30);
    S("Luau.Closure_Env", 0x10);
    S("Luau.Closure_Proto", 0x18);
    S("Luau.Closure_CFn", 0x28);
    S("Luau.Closure_IsC", 0x05);
    S("Luau.Table_Metatable", 0x10);
    S("Luau.Table_Readonly", 0x06);
    S("Identity.ThreadIdentity", 8);

    // Instance / DataModel layout.
    S("Misc.DataModel", 0x1F8);
    S("Misc.ScriptContext", 0x440);
    S("Misc.Children", 0x70);
    S("Misc.Parent", 0x60);
    S("Misc.GameLoaded", 0x5E8);
    S("Misc.IsLoaded", 0x480);
    S("Instance.ClassDescriptor", 0x18);

    // TaskScheduler layout.
    S("TaskScheduler.FrameTimeSlot", 0xB0);
    S("TaskScheduler.JobStart", 0xC8);
    S("TaskScheduler.JobEnd", 0xD0);
    S("TaskScheduler.JobEntryStride", 0x10);
    S("TaskScheduler.JobName0", 0x18);
    S("TaskScheduler.JobName1", 0xF8);
    S("TaskScheduler.JobVtableStepSlot", 0x8);

    // Identity / TLS layout.
    S("Identity.TlsIdentity", 0x0);
    S("Identity.TlsCapabilities", 0x20);
    S("Identity.TlsRecompute", 0x30);
    S("Identity.TlsEngineCapabilities", 0x28);
    S("Identity.ExtraSpaceShared", 0x18);
    S("Identity.ExtraSpaceIdentity", 0x58);
    S("Identity.ExtraSpaceCapabilities", 0x80);
    S("Identity.SharedScriptContext", 0x18);
    S("Identity.ExtraSpaceSourcePtr", 0x90);
    S("Identity.RobloxScriptCapability", 8);
    S("Identity.FullCapabilities", 0x203FFFFFFFFFFF3FULL);
    S("Identity.NamedCapabilities", 0x3FFFFFFFFFFF00ULL);

    // GlobalState.
    S("GlobalState.Base", 0x438);
    S("GlobalState.Stride", 0x320);
    S("GlobalState.Field", 0);
    S("GlobalState.Count", 2);
    S("GlobalState.Transform", 3);

    // FastFlags registry layout.
    S("FastFlags.RegistryEnd", 0x8);
    S("FastFlags.RegistryBuckets", 0x18);
    S("FastFlags.RegistryMask", 0x30);
    S("FastFlags.NodeNext", 0x8);
    S("FastFlags.NodeKey", 0x10);
    S("FastFlags.NodeKeyLength", 0x20);
    S("FastFlags.NodeKeyCapacity", 0x28);
    S("FastFlags.NodeDescriptor", 0x30);
    S("FastFlags.DescriptorStorage", 0x20);
    S("FastFlags.BucketStride", 16);
    S("FastFlags.BucketTail", 0x0);
    S("FastFlags.BucketHead", 0x8);
    S("FastFlags.DescriptorSource", 0x10);
    S("FastFlags.DescriptorType", 0x14);
    S("FastFlags.DescriptorCached", 0x28);
    S("FastFlags.DescriptorTypeText", 2);
    S("FastFlags.DescriptorTypeInt", 3);
    S("FastFlags.DescriptorTypeBool", 4);

    // Reflection / property descriptors.
    S("Reflection.ClassDescriptor", 0x18);
    S("Reflection.ClassName", 0x8);
    S("Reflection.PropertyName", 0x8);
    S("Reflection.PropertyTypeInfo", 0x70);
    S("Reflection.PropertyGetSet", 0xB8);
    S("Reflection.PropertyBitFlags", 0xB4);
    S("Reflection.PropertyScriptableBit", 4);
    S("Reflection.SharedStringData", 0x10);
    S("Reflection.PropertyAccessorGetSlot", 0x18);
    S("Reflection.PropertyAccessorSetSlot", 0x20);
    S("Reflection.TypeId", 0x30);
    S("Reflection.SharedStringTypeId", 63);
    S("Reflection.SharedStringProbeFirst", 0x8);
    S("Reflection.SharedStringProbeLast", 0x60);

    // StdString (MSVC x64).
    S("StdString.Size", 0x10);
    S("StdString.Capacity", 0x18);
    S("StdString.SmallCapacity", 16);

    // Events / callbacks.
    S("Events.ClassDescriptorEventMap", 0x210);
    S("Events.DescriptorName", 0x8);
    S("Events.DescriptorOwner", 0x30);
    S("Events.DescriptorMemberOffset", 0x90);
    S("Events.ConnectSlot", 0x8);
    S("Events.IsScriptableSlot", 0x18);
    S("Callbacks.DescriptorMemberOffset", 0x88);
    S("Callbacks.DescriptorMemberFunction", 0x90);
    S("Callbacks.Target", 0x18);
    S("Callbacks.FunctorState", 0x0);
    S("Callbacks.StateThreadRef", 0x20);

    // Connection / Signal.
    S("Connection.Invoke", 0x8);
    S("Connection.Next", 0x10);
    S("Connection.Prev", 0x18);
    S("Connection.Signal", 0x20);
    S("Connection.Destroy", 0x28);
    S("Connection.Weaks", 0x4);
    S("Connection.PrevFlagMask", 7);
    S("Connection.DestroyFlagBit", 2);
    S("Connection.Slot", 0x30);
    S("Connection.SlotControl", 0x38);
    S("Connection.Size", 0x40);
    S("Connection.SlotName", 0x28);
    S("Connection.SlotThreadRef", 0x90);
    S("Connection.SlotInvokeSlot", 0x18);
    S("Connection.SlotCancelled", 0x20);
    S("Connection.SlotOnce", 0xB5);
    S("Connection.SlotConsumed", 0xB6);
    S("Connection.SlotWaitingThread", 0x38);
    S("Connection.SlotKind", 0x50);
    S("Connection.SlotCallbackRef", 0x68);
    S("Connection.SlotKindCallback", 1);

    S("Signals.ConnectionHead", 0x8);
    S("Signals.GuardMask", 0x10);
    S("Signals.IterGuard", 0x14);
    S("Signals.Weaks", 0x4);
    S("Signals.IteratorCurrent", 0x8);

    S("ThreadRef.Ref", 0x10);
    S("ThreadRef.Control", 0x18);
    S("ThreadRef.Thread", 0x28);
    S("ThreadRef.ThreadRefId", 0x30);
    S("ThreadRef.ValueRefId", 0x34);

    S("RenderStep.Bindings", 0x110);
    S("RenderStep.BindingSize", 0x50);
    S("RenderStep.BindingName", 0x0);
    S("RenderStep.BindingFunction", 0x20);

    S("StdMap.Left", 0x0);
    S("StdMap.Parent", 0x8);
    S("StdMap.Right", 0x10);
    S("StdMap.IsNil", 0x19);
    S("StdMap.Key", 0x20);
    S("StdMap.Value", 0x28);

    // Requested / misc internal layouts.
    S("Requested.ClassMemberMap", 0x1E8);
    S("Requested.ClassMembers", 0x1E8);
    S("Requested.MemberKindCallback", 4);
    S("Requested.ExecutionOwner", 0x100);
    S("Requested.ParallelFlag", 0x58D);
    S("Requested.TypeIdOffset", 0x30);
    S("Requested.TypeName", 0x8);
    S("Requested.KindInt", 2);
    S("Requested.KindInt64", 3);
    S("Requested.KindFloat", 4);
    S("Requested.KindDouble", 5);
    S("Requested.KindInstance", 8);
    S("Requested.DescriptorParameters", 0x60);
    S("Requested.SourcePublishSlot", 0x18);
    S("Requested.CallbackAsynchronous", 0x80);
    S("Requested.CallbackStorage", 0x88);
    S("Requested.FunctionManager", 0x18);
    S("Requested.AsyncWrapperFunction", 0x10);
    S("Requested.ModuleGlobalState", 0x130);
    S("Requested.ModuleState", 0x138);
    S("Requested.ModuleSharedStates", 0x160);
    S("Requested.ScriptContextModules", 0xC0);
    S("Requested.ParentLocked", 0x94);
    S("Requested.ParentLockedMask", 1);
    S("Requested.VariantOperations", 0x8);
    S("Requested.VariantData", 0x10);
    S("Requested.VariantDestroySlot", 0x10);
    S("Requested.VariantSize", 0x50);
    S("Requested.VmOwner", 0x1A0);
    S("Requested.VmState", 0x118);
    S("Requested.ActorVm", 0x290);
    S("Requested.SharedScriptVmState", 0x30);
    S("Requested.LiveThread", 0x28);
    S("Requested.Pool", 0x180);
    S("Requested.PoolStride", 0x320);
    S("Requested.Guard", 0x178);
    S("Requested.QueueOffset", 0xF10);

    S("Scripts.RequireBypass", 0xB58);
    S("Scripts.LocalScriptByteCode", 0x178);
    S("Scripts.ModuleScriptByteCode", 0x120);
    S("Scripts.LocalScriptProtectedString", 0x170);
    S("Scripts.ModuleScriptProtectedString", 0x118);

    S("BytecodeOffset.Pointer", 0x18);
    S("BytecodeOffset.Size", 0x28);
    S("BytecodeOffset.SweepFirst", 0x40);
    S("BytecodeOffset.SweepLast", 0x400);
    S("BytecodeOffset.ChaseFirst", 0x100);
    S("BytecodeOffset.ChaseLast", 0x1C0);
    S("BytecodeOffset.ChaseStride", 0x40);

    S("Primitive.Part", 0x178);
    S("Primitive.World", 0x200);
    S("Primitive.Owner", 0x48);
    S("Primitive.OwnerBias", 0x10);
    S("Primitive.ProbeFirst", 0x100);
    S("Primitive.ProbeLast", 0x400);

    S("Raknet.AbstractStreamData", 0x8);
    S("Raknet.AbstractStreamSize", 0x10);
    S("Raknet.PacketLength", 0x30);
    S("Raknet.PacketData", 0x38);
    S("Raknet.AddressSize", 48);
    S("Raknet.PeTimeStamp", timestamp);
    S("Raknet.RbxConnInnerOff", 0xA40);
    S("Raknet.RbxConnPayloadData", 0x10);
    S("Raknet.RbxConnPayloadLength", 0x30);
    S("Raknet.RbxConnElemStride", 0x58);
    S("Raknet.RbxConnElemInlineFlag", 0x38);
    S("Raknet.RbxConnElemOffset", 0x40);
    S("Raknet.RbxConnElemData", 0x0);
    S("Raknet.RbxConnElemEnd", 0x8);
    S("Raknet.RbxConnElemInlineData", 0x18);
    S("Raknet.RbxConnElemInlineEnd", 0x20);

    S("Guards.FreeBlockFrame", 0x38);
    S("Guards.VmStateRegA", 12);
    S("Guards.VmPcRegA", 15);
    S("Guards.VmStateRegB", 12);
    S("Guards.VmPcRegB", 15);
    S("Guards.ResumeCmpSize", 7);

    // RemoteEvent dispatch layout (stable ABI offsets used by signals_api).
    S("Requested.RemoteEventOwningInstance", 0x18);
    S("Requested.RemoteEventSignature", 0x60);
    S("Requested.RemoteEventSignatureStride", 0x70);
    S("Requested.RemoteEventSignatureTypeOffset", 0x8);
    S("Requested.RaiseEventVftSlot", 0x18);
}

// ---------------------------------------------------------------------------
// RTTI vtables
// ---------------------------------------------------------------------------
void detect_rtti_values(const RttiDatabase& rtti, OffsetsResult& out) {
    auto set_primary = [&](const char* raw_sub, const char* key) {
        if (auto v = rtti.primary_vtable(raw_sub); v) out.set(key, *v, "rtti");
    };
    set_primary("?AVScriptContext@RBX@", "Misc.ScriptContextVtable0");
    set_primary("?AVDataModel@RBX@", "Rtti.DataModelVtable");
    set_primary("?AV?$FunctionScriptSlotImpl@$0A@@Lua@RBX@@", "Signals.SlotVtableLua");
    set_primary("?AV?$FunctionScriptSlotImpl@$00@Lua@RBX@@", "Signals.SlotVtableLuaProtected");
    set_primary("?AVWaitScriptSlot@Lua@RBX@@", "Signals.SlotVtableWait");

}

// ---------------------------------------------------------------------------
// RakNet RakPeer / Network::Client vtables and send-slot discovery
// ---------------------------------------------------------------------------
void detect_raknet_tables(const FlatImage& img, const RttiDatabase& rtti, OffsetsResult& out) {
    const SectionInfo* text = img.section(".text");
    if (!text) return;
    const u64 text_lo = img.image_base + text->va;
    const u64 text_hi = text_lo + text->vsize;
    auto readq = [&](u64 rva, u64& v) -> bool {
        if (rva + 8 > img.bytes.size()) return false;
        std::memcpy(&v, img.bytes.data() + rva, 8);
        return true;
    };

    if (auto v = rtti.primary_vtable("?AVRakPeer@RakNet@@" ); v) {
        const u64 vt = *v;
        out.set("Raknet.PeerVTable", vt, "rtti");
        u32 slots = 0;
        for (u32 i = 0; i < 512; ++i) {
            u64 p = 0;
            if (!readq(vt + static_cast<u64>(i) * 8, p)) break;
            if (p < text_lo || p >= text_hi) break;
            slots = i + 1;
        }
        if (slots) out.set("Raknet.PeerVTableSlots", slots, "vtable-scan");
        auto find_slot = [&](const char* fn_key, const char* slot_key) {
            if (!out.has(fn_key)) return;
            const u64 target = img.image_base + out.value(fn_key);
            for (u32 i = 0; i < slots; ++i) {
                u64 p = 0;
                if (!readq(vt + static_cast<u64>(i) * 8, p)) break;
                if (p == target) {
                    out.set(slot_key, static_cast<u64>(i) * 8, "vtable-scan");
                    break;
                }
            }
        };
        find_slot("Raknet.SendShared", "Raknet.SendSharedSlot");
        find_slot("Raknet.SendStream", "Raknet.SendStreamSlot");
        find_slot("Raknet.SendRaw", "Raknet.SendRawSlot");
    }
    if (auto v = rtti.primary_vtable("?AVClient@Network@RBX@@")) {
        out.set("Raknet.ClientVTable", *v, "rtti");
    }
    if (auto v = rtti.primary_vtable("?AVRbxTransportConnection@NetworkBase@RBX@@")) {
        const u64 vt = *v;
        out.set("Raknet.RbxConnVTable", vt, "rtti");
        u32 slots = 0;
        for (u32 i = 0; i < 128; ++i) {
            u64 p = 0;
            if (!readq(vt + static_cast<u64>(i) * 8, p)) break;
            if (p < text_lo || p >= text_hi) break;
            slots = i + 1;
        }
        if (slots) out.set("Raknet.RbxConnVTableSlots", slots, "vtable-scan");
        auto find_conn_slot = [&](const char* fn_key, const char* slot_key) {
            if (!out.has(fn_key)) return;
            const u64 target = img.image_base + out.value(fn_key);
            for (u32 i = 0; i < slots; ++i) {
                u64 p = 0;
                if (!readq(vt + static_cast<u64>(i) * 8, p)) break;
                if (p == target) {
                    out.set(slot_key, static_cast<u64>(i) * 8, "vtable-scan");
                    break;
                }
            }
        };
        find_conn_slot("RbxTransport.Client.Send", "Raknet.RbxConnSendRawSlot");
        find_conn_slot("RbxTransport.Client.SendStream", "Raknet.RbxConnSendSlot");
        // SendRaw/Send dereference the inner RtcAppConnection at [conn + off].
        for (u32 i = 0; i < slots; ++i) {
            u64 p = 0;
            if (!readq(vt + static_cast<u64>(i) * 8, p)) break;
            if (p < text_lo || p >= text_hi) continue;
            const u64 fn_rva = p - img.image_base;
            const u64 seg_end = std::min<u64>(img.bytes.size(), fn_rva + 0x180);
            for (u64 q = fn_rva; q + 11 <= seg_end; ++q) {
                const u8* b = img.bytes.data() + q;
                if (b[0] == 0x48 && b[1] == 0x8B && (b[2] == 0x8F || b[2] == 0x8B || b[2] == 0x8E) &&
                    b[7] == 0x48 && b[8] == 0x8B && b[9] == 0x01) {
                    u32 member = 0;
                    std::memcpy(&member, b + 3, 4);
                    if (member >= 0x400 && member <= 0x2000) {
                        out.set("Raknet.RbxConnInnerOff", member, "pattern");
                        break;
                    }
                }
            }
            if (out.has("Raknet.RbxConnInnerOff")) break;
        }
        // Receive-drain slot: copies inner 0x70-byte messages into 0x58-byte
        // out-vector elements (add qword ptr [rdi+8], 0x58 / add rbx, 0x70).
        static const u8 kElemAdd[] = { 0x48, 0x83, 0x47, 0x08, 0x58 };
        static const u8 kSrcAdd[] = { 0x48, 0x83, 0xC3, 0x70 };
        for (u32 i = 0; i < slots; ++i) {
            u64 p = 0;
            if (!readq(vt + static_cast<u64>(i) * 8, p)) break;
            if (p < text_lo || p >= text_hi) continue;
            const u64 fn_rva = p - img.image_base;
            if (fn_rva >= img.bytes.size()) continue;
            const u64 seg_end = std::min<u64>(img.bytes.size(), fn_rva + 0x180);
            bool has_elem = false, has_src = false;
            for (u64 q = fn_rva; q + sizeof(kElemAdd) <= seg_end; ++q) {
                if (!has_elem && std::memcmp(img.bytes.data() + q, kElemAdd, sizeof(kElemAdd)) == 0) has_elem = true;
                if (!has_src && q + sizeof(kSrcAdd) <= seg_end &&
                    std::memcmp(img.bytes.data() + q, kSrcAdd, sizeof(kSrcAdd)) == 0) has_src = true;
                if (has_elem && has_src) break;
            }
            if (has_elem && has_src) {
                out.set("Raknet.RbxConnRecvSlot", static_cast<u64>(i) * 8, "pattern");
                break;
            }
        }
    }
    if (auto v = rtti.primary_vtable("?AVRtcAppConnection@Impl@RbxTransport@RBX@@")) {
        const u64 vt = *v;
        out.set("Raknet.RtcAppVTable", vt, "rtti");
        if (out.has("RbxTransport.App.Send")) {
            const u64 text_len = text_hi - text_lo;
            for (u32 i = 0; i < 64; ++i) {
                u64 p = 0;
                if (!readq(vt + static_cast<u64>(i) * 8, p)) break;
                if (p < text_lo || p >= text_hi) break;
                const u64 fn_rva = p - img.image_base;
                const u64 seg_end = std::min<u64>(img.bytes.size(), fn_rva + 0x100);
                const u64 app_send = out.value("RbxTransport.App.Send");
                bool found = false;
                for (u64 q = fn_rva; q + 5 <= seg_end; ++q) {
                    if (img.bytes[q] != 0xE8) continue;
                    int32_t rel = 0;
                    std::memcpy(&rel, img.bytes.data() + q + 1, 4);
                    const int64_t target = static_cast<int64_t>(q) + 5 + rel;
                    if (target == static_cast<int64_t>(app_send)) { found = true; break; }
                }
                if (found) {
                    out.set("Raknet.RtcAppSendSlot", static_cast<u64>(i) * 8, "vtable-scan");
                    break;
                }
                (void)text_len;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Luau tables, zero objects, guards
// ---------------------------------------------------------------------------
void detect_luau_and_guards(const FlatImage& img, OffsetsResult& out) {
    const SectionInfo* text = img.section(".text");
    const SectionInfo* rdata = img.section(".rdata");
    if (!text || !rdata) return;

    // --- OpcodeLookupTable: most-referenced .rdata target inside LuauExecute's function.
    {
        const u32 exec_rva = static_cast<u32>(out.value("Luau.LuauExecute"));
        if (exec_rva && img.is_text(exec_rva)) {
            // Locate the main interpreter body near luau_execute's entry (the exported entry is a
            // tiny thunk; the real VM loop is the largest .pdata function in its neighborhood).
            u32 fn_begin = exec_rva;
            u32 fn_end = exec_rva;
            // The exported entry point is split into several tiny .pdata chunks; the first large
            // chunk that follows is the VM dispatch body (a second similarly sized VM loop exists
            // right after it).
            for (const auto& rf : img.functions) {
                if (rf.EndAddress <= exec_rva) continue;
                if (rf.BeginAddress + 0x30000 < exec_rva) continue;
                const u32 len = (rf.EndAddress > rf.BeginAddress) ? (rf.EndAddress - rf.BeginAddress) : 0;
                if (len >= 0x8000) {
                    fn_begin = rf.BeginAddress;
                    fn_end = rf.EndAddress;
                    break;
                }
            }
            if (fn_end <= fn_begin) {
                fn_begin = exec_rva;
                fn_end = std::min<u32>(static_cast<u32>(text->va + text->vsize),
                                       std::min<u32>(static_cast<u32>(img.bytes.size()), exec_rva + 0x60000));
            }
            std::unordered_map<u32, u32> counts;
            const u64 rdata_begin = rdata->va;
            const u64 rdata_end = static_cast<u64>(rdata->va) + rdata->vsize;
            for (u64 pos = fn_begin; pos + 7 <= fn_end; ++pos) {
                const u8 b0 = img.bytes[pos];
                if ((b0 == 0x48 || b0 == 0x4C) && img.bytes[pos + 1] == 0x8D &&
                    (img.bytes[pos + 2] & 0xC7) == 0x05) {
                    int32_t disp = 0;
                    std::memcpy(&disp, img.bytes.data() + pos + 3, 4);
                    const int64_t tgt = static_cast<int64_t>(pos) + 7 + disp;
                    if (tgt >= static_cast<int64_t>(rdata_begin) &&
                        tgt < static_cast<int64_t>(rdata_end)) {
                        const u32 trva = static_cast<u32>(tgt);
                        // Exclude zero-initialized globals (luaO_nilobject / luaH_dummynode etc.).
                        bool zero16 = true;
                        if (static_cast<u64>(trva) + 16 <= img.bytes.size()) {
                            for (int i = 0; i < 16; ++i)
                                if (img.bytes[trva + i] != 0) { zero16 = false; break; }
                        } else {
                            zero16 = false;
                        }
                        if (!zero16) counts[trva]++;
                    }
                }
            }
            u32 best = 0, best_count = 0;
            for (const auto& [tgt, c] : counts) {
                if (c > best_count) {
                    best = tgt;
                    best_count = c;
                }
            }
            if (std::getenv("RBX_OFFSET_DEBUG")) {
                std::vector<std::pair<u32, u32>> sorted(counts.begin(), counts.end());
                std::sort(sorted.begin(), sorted.end(), [](auto& a, auto& b) { return a.second > b.second; });
                std::fprintf(stderr, "[debug] interpreter 0x%X..0x%X top rdata targets:\n", fn_begin, fn_end);
                for (size_t i = 0; i < std::min<size_t>(sorted.size(), 12); ++i) {
                    const u32 t = sorted[i].first;
                    std::fprintf(stderr, "  0x%X count=%u bytes=", t, sorted[i].second);
                    for (int b = 0; b < 8 && static_cast<u64>(t) + b < img.bytes.size(); ++b)
                        std::fprintf(stderr, "%02X ", img.bytes[t + b]);
                    std::fprintf(stderr, "\n");
                }
            }
            if (best && best_count >= 3) out.set("OpcodeLookupTable", best, "xref-histogram");
        }
    }

    // --- LuaNil (luaO_nilobject) & LuaDummy (luaH_dummynode): zero-filled .rdata objects
    //     that are referenced by an enormous number of RIP-relative LEA instructions.
    {
        std::unordered_map<u32, u32> refs;
        const u64 rdata_begin = rdata->va;
        const u64 rdata_end = std::min<u64>(static_cast<u64>(rdata->va) + rdata->vsize, img.bytes.size());
        for (u64 pos = text->va; pos + 7 <= std::min<u64>(static_cast<u64>(text->va) + text->vsize, img.bytes.size()); ++pos) {
            const u8 b0 = img.bytes[pos];
            if ((b0 == 0x48 || b0 == 0x4C) && img.bytes[pos + 1] == 0x8D &&
                (img.bytes[pos + 2] & 0xC7) == 0x05) {
                int32_t disp = 0;
                std::memcpy(&disp, img.bytes.data() + pos + 3, 4);
                const int64_t tgt = static_cast<int64_t>(pos) + 7 + disp;
                if (tgt >= static_cast<int64_t>(rdata_begin) && tgt < static_cast<int64_t>(rdata_end))
                    refs[static_cast<u32>(tgt)]++;
            }
        }
        struct ZeroCand { u32 rva; u32 count; u32 zero_ahead; };
        std::vector<ZeroCand> cands;
        for (const auto& [rva, count] : refs) {
            if (count < 32) continue;
            if (static_cast<u64>(rva) + 16 > img.bytes.size()) continue;
            bool zero16 = true;
            for (int i = 0; i < 16; ++i) if (img.bytes[rva + i] != 0) { zero16 = false; break; }
            if (!zero16) continue;
            u32 z = 0;
            while (z < 0x80 && static_cast<u64>(rva) + z < img.bytes.size() && img.bytes[rva + z] == 0) ++z;
            cands.push_back({rva, count, z});
        }
        std::sort(cands.begin(), cands.end(), [](const ZeroCand& a, const ZeroCand& b) { return a.count > b.count; });
        u32 lua_nil = 0, lua_dummy = 0;
        if (!cands.empty()) {
            lua_nil = cands[0].rva;
            for (const auto& c : cands) {
                if (c.rva != lua_nil && c.zero_ahead >= 32 && c.count >= 32) {
                    lua_dummy = c.rva;
                    break;
                }
            }
        }
        if (lua_nil) out.set("Luau.LuaNil", lua_nil, "xref-zero-object");
        if (lua_dummy) out.set("Luau.LuaDummy", lua_dummy, "xref-zero-object");
    }

    // --- VM default-case trap blocks: three consecutive `mov ecx,0x25; int 0x29` followed by
    //     the common error-call sequence `mov r8,[r14]; lea rdx,[r13+0x10]`.
    {
        // Three consecutive `mov ecx,0x25; int 0x29` traps followed by mov r8,[r14].
        static const u8 trap_seq[] = {
            0xB9, 0x25, 0x00, 0x00, 0x00, 0xCD, 0x29,
            0xB9, 0x25, 0x00, 0x00, 0x00, 0xCD, 0x29,
            0xB9, 0x25, 0x00, 0x00, 0x00, 0xCD, 0x29,
            0x4D, 0x8B, 0x06};
        const auto hits = find_exact_bytes(img, text, std::vector<u8>(trap_seq, trap_seq + sizeof(trap_seq)), 8);
        std::vector<u32> sites;
        for (u32 h : hits) sites.push_back(h + 14);  // third trap begins after two 7-byte traps
        std::sort(sites.begin(), sites.end());
        if (sites.size() >= 2) {
            out.set("Guards.VmDefaultCaseB", sites.front(), "semantic-trap");
            out.set("Guards.VmDefaultCaseA", sites.back(), "semantic-trap");
        }
    }

    // --- luaM free-block guard: unique prologue of freeblock(); frame size + fault instruction.
    {
        // sub rsp, <frame>; mov r10,[rcx+0x20]; sub r8,8; mov r9d,edx;
        // mov r11,rcx; mov rdx,[r10]
        static const u8 suffix[] = {0x4C, 0x8B, 0x51, 0x20, 0x49, 0x83, 0xE8, 0x08,
                                    0x44, 0x8B, 0xCA, 0x4C, 0x8B, 0xD9, 0x49, 0x8B, 0x10};
        std::vector<u32> hits;
        const u64 t0 = text->va;
        const u64 t1 = std::min<u64>(static_cast<u64>(text->va) + text->vsize, img.bytes.size());
        for (u64 p = t0; p + 4 + sizeof(suffix) <= t1; ++p) {
            if (img.bytes[p] != 0x48 || img.bytes[p + 1] != 0x83 || img.bytes[p + 2] != 0xEC)
                continue;
            if (std::memcmp(img.bytes.data() + p + 4, suffix, sizeof(suffix)) == 0) {
                hits.push_back(static_cast<u32>(p));
                if (hits.size() >= 4) break;
            }
        }
        if (hits.size() == 1) {
            const u32 fn = hits[0];
            const u32 frame = img.bytes[fn + 3];
            out.set("Guards.FreeBlockFrame", frame, "semantic-prologue");
            out.set("Guards.FreeBlockFault", fn + 0x12, "semantic-prologue");
        }
    }

    // --- Resume guard inside ScriptContext::Resume.
    {
        u32 site = 0;
        if (out.has("ScriptContext.Resume")) {
            const u32 fn = static_cast<u32>(out.value("ScriptContext.Resume"));
            u32 fn_end = img.func_end(fn);
            if (fn_end == 0 || fn_end <= fn || fn_end > img.bytes.size())
                fn_end = std::min<u32>(fn + 0x8000, static_cast<u32>(img.bytes.size()));
            for (u32 p = fn; p + 13 <= fn_end; ++p) {
                if (img.bytes[p] == 0x80 && img.bytes[p + 1] == 0xB8 && img.bytes[p + 6] == 0x00 &&
                    img.bytes[p + 7] == 0x0F && img.bytes[p + 8] == 0x85) {
                    if (p + 13 + 3 <= fn_end && img.bytes[p + 13] == 0x49 && img.bytes[p + 14] == 0x69 &&
                        img.bytes[p + 15] == 0x12) {
                        site = p;
                        break;
                    }
                    if (site == 0) site = p;
                }
            }
        }
        if (site == 0) {
            // cmp byte ptr [rax+disp32], 0; jne rel32; imul r10, qword ptr [r10]
            const u64 t0 = text->va;
            const u64 t1 = std::min<u64>(static_cast<u64>(text->va) + text->vsize, img.bytes.size());
            for (u64 p = t0; p + 17 <= t1; ++p) {
                const u8* b = img.bytes.data() + p;
                if (b[0] == 0x80 && b[1] == 0xB8 && b[6] == 0x00 && b[7] == 0x0F &&
                    b[8] == 0x85 && b[13] == 0x49 && b[14] == 0x69 && b[15] == 0x12) {
                    site = static_cast<u32>(p);
                    break;
                }
            }
        }
        if (site) {
            int32_t rel = 0;
            std::memcpy(&rel, img.bytes.data() + site + 9, 4);
            const u32 skip = static_cast<u32>(static_cast<int64_t>(site) + 13 + rel);
            out.set("Guards.ResumeSite", site, "semantic-guard");
            out.set("Guards.ResumeContinue", site + 7, "semantic-guard");
            out.set("Guards.ResumeSkip", skip, "semantic-guard");
            out.set("Guards.ResumeCmpSize", 7, "semantic-guard");
        }
    }
}

// ---------------------------------------------------------------------------
// Live process helpers
// ---------------------------------------------------------------------------
struct LiveDataSection {
    bool ok = false;
    u32 va = 0;
    u32 size = 0;
    std::vector<u8> bytes;
    std::vector<std::pair<u32, u64>> globals;  // (data section RVA, value)
};

bool read_live_section(Process& proc, const ModuleInfo& exe, const SectionInfo& sec,
                       std::vector<u8>& out) {
    out.assign(sec.vsize, 0);
    bool any = false;
    for (u32 off = 0; off < sec.vsize; off += 0x1000) {
        const size_t len = std::min<size_t>(0x1000, sec.vsize - off);
        if (proc.read(exe.base + sec.va + off, out.data() + off, len)) {
            any = true;
            continue;
        }
        if (proc.read_memory_with_fallback(exe.base + sec.va + off, out.data() + off, len)) any = true;
    }
    return any;
}

bool read_msvc_string(Process& proc, u64 str_addr, std::string& out, u64* out_len = nullptr,
                      u64* out_cap = nullptr) {
    u64 hdr[4]{};
    if (!proc.read(str_addr, hdr, sizeof(hdr))) return false;
    const u64 len = hdr[2];
    const u64 cap = hdr[3];
    if (out_len) *out_len = len;
    if (out_cap) *out_cap = cap;
    if (len == 0 || len > 160 || cap < len || cap > 0x2000) return false;
    std::string s;
    if (cap >= 16) {
        const u64 ptr = hdr[0];
        if (!canonical_ptr(ptr)) return false;
        s.resize(static_cast<size_t>(len));
        if (!proc.read(ptr, s.data(), static_cast<size_t>(len))) return false;
    } else {
        s.assign(reinterpret_cast<const char*>(hdr), static_cast<size_t>(std::min<u64>(len, 16)));
    }
    if (!printable(s)) return false;
    out = std::move(s);
    return true;
}

// ---------------------------------------------------------------------------
// Live TaskScheduler detection
// ---------------------------------------------------------------------------
struct JobInfo {
    u64 a = 0;
    u64 b = 0;
    std::string name;
};

struct TaskSchedulerInfo {
    bool found = false;
    u32 global_rva = 0;
    u64 object = 0;
    u32 job_start = 0x0;
    u32 job_end = 0x0;
    u64 job_array_begin = 0;
    u64 job_array_end = 0;
    u32 job_stride = 16;
    u32 frame_slot = 0;
    u32 name_offset = 0;
    u32 alt_name_offset = 0;
    std::vector<JobInfo> jobs;
};

bool probe_ts_object(Process& proc, u64 p, u64 exe_base, u64 exe_size, TaskSchedulerInfo& ts) {
    u8 buf[0x110]{};
    if (!proc.read(p, buf, sizeof(buf))) return false;

    for (u32 s = 0x40; s <= 0xE0; s += 8) {
        const u64 start = read_u64(buf + s);
        const u64 end = read_u64(buf + s + 8);
        if (!canonical_ptr(start) || !canonical_ptr(end) || end <= start) continue;
        const u64 diff = end - start;
        if (diff % 0x10 != 0) continue;
        const u64 count = diff / 0x10;
        if (count < 4 || count > 4096) continue;

        const u64 sample_count = std::min<u64>(count, 8);
        int valid_names = 0;
        int valid_vtables = 0;
        for (u64 si = 0; si < sample_count; ++si) {
            const u64 idx = (si * (count - 1)) / (sample_count - 1);
            u64 entry[2]{};
            if (!proc.read(start + idx * 0x10, entry, sizeof(entry))) break;
            if (!canonical_ptr(entry[0])) break;
            const u64 vt = proc.read_or<u64>(entry[0], 0);
            if (vt >= exe_base && vt < exe_base + exe_size) ++valid_vtables;
            std::string name;
            if (read_msvc_string(proc, entry[0] + 0x18, name) && name.size() <= 96) ++valid_names;
        }
        if (valid_names == static_cast<int>(sample_count) &&
            valid_vtables == static_cast<int>(sample_count)) {
            ts.found = true;
            ts.object = p;
            ts.job_start = s;
            ts.job_end = s + 8;
            ts.job_array_begin = start;
            ts.job_array_end = end;
            ts.job_stride = 16;
            return true;
        }
    }
    return false;
}

bool find_task_scheduler(Process& proc, const ModuleInfo& exe, const SectionInfo& data_sec,
                         LiveDataSection& live, TaskSchedulerInfo& ts) {
    (void)data_sec;
    std::unordered_set<u64> tried;
    for (const auto& [rva, val] : live.globals) {
        if (!tried.insert(val).second) continue;
        TaskSchedulerInfo tmp;
        if (probe_ts_object(proc, val, exe.base, exe.size, tmp)) {
            tmp.global_rva = rva;
            ts = std::move(tmp);
            break;
        }
    }
    if (!ts.found) return false;

    // Enumerate all jobs to recover names, RenderJob, and job-name offsets.
    const u64 count = (ts.job_array_end - ts.job_array_begin) / ts.job_stride;
    const u64 scan_count = std::min<u64>(count, 4096);
    for (u64 i = 0; i < scan_count; ++i) {
        u64 entry[2]{};
        if (!proc.read(ts.job_array_begin + i * ts.job_stride, entry, sizeof(entry))) continue;
        if (!canonical_ptr(entry[0])) continue;
        JobInfo j;
        j.a = entry[0];
        j.b = entry[1];
        if (!read_msvc_string(proc, j.a + 0x18, j.name)) {
            // Some job layouts carry the name at +0xF8 instead.
            if (read_msvc_string(proc, j.a + 0xF8, j.name)) ts.alt_name_offset = 0xF8;
        } else {
            ts.name_offset = 0x18;
        }
        ts.jobs.push_back(std::move(j));
    }
    if (ts.name_offset == 0 && ts.alt_name_offset == 0) return false;
    if (ts.name_offset == 0) ts.name_offset = 0x18;

    // FrameTimeSlot: a double reciprocal frame interval (1/FPS) before the job array.
    u8 tsbuf[0x100]{};
    if (proc.read(ts.object, tsbuf, sizeof(tsbuf))) {
        for (u32 off = 0x80; off + 8 <= 0xE8; off += 8) {
            double d = 0;
            std::memcpy(&d, tsbuf + off, 8);
            if (!(d > 0.001 && d < 0.02)) continue;
            const double inv = 1.0 / d;
            const double rounded = std::round(inv);
            if (rounded >= 30.0 && rounded <= 1000.0 && std::fabs(inv - rounded) < 0.002) {
                ts.frame_slot = off;
                break;
            }
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Live FastFlags registry detection
// ---------------------------------------------------------------------------
struct FastFlagsInfo {
    bool found = false;
    u32 global_rva = 0;
    u64 object = 0;
    u64 buckets = 0;
    u32 buckets_off = 0x18;
    u32 mask_off = 0x30;
    u32 end_off = 0x8;
    u32 node_next_off = 0x8;
    u32 node_key_off = 0x10;
    u32 node_descriptor_off = 0x30;
    u32 bucket_stride = 16;
};

bool probe_ff_registry(Process& proc, u64 p, FastFlagsInfo& ff) {
    u8 buf[0x80]{};
    if (!proc.read(p, buf, sizeof(buf))) return false;

    for (u32 mask_off : {0x30u, 0x28u, 0x38u, 0x20u, 0x40u}) {
        const u64 mask = read_u64(buf + mask_off);
        const u64 next = read_u64(buf + mask_off + 8);
        if (mask < 0xFF || mask > 0x1FFFFF || (mask & (mask + 1)) != 0) continue;
        if (next != mask + 1) continue;

        // Bucket vector is (mask+1)*16 bytes; its pointer/end/cap precede the mask field.
        for (u32 b_off = 8; b_off + 8 <= mask_off; b_off += 8) {
            const u64 bptr = read_u64(buf + b_off);
            const u64 bend = read_u64(buf + b_off + 8);
            if (!canonical_ptr(bptr) || !canonical_ptr(bend)) continue;
            if (bend < bptr || (bend - bptr) != (mask + 1) * 16) continue;

            // Look for a non-empty bucket and validate a key string + descriptor.
            u64 node = 0;
            u8 bucket_hdr[16]{};
            for (u64 bi = 0; bi < std::min<u64>(mask + 1, 128); ++bi) {
                if (!proc.read(bptr + bi * 16, bucket_hdr, sizeof(bucket_hdr))) break;
                const u64 tail = read_u64(bucket_hdr);
                const u64 head = read_u64(bucket_hdr + 8);
                if (canonical_ptr(tail) && canonical_ptr(head) && tail != head) {
                    node = tail;
                    break;
                }
            }
            if (!node) continue;
            std::string key;
            if (!read_msvc_string(proc, node + 0x10, key)) continue;
            u64 key_len = 0, key_cap = 0;
            read_msvc_string(proc, node + 0x10, key, &key_len, &key_cap);
            const u64 desc = proc.read_or<u64>(node + 0x30, 0);
            if (!canonical_ptr(desc)) continue;
            const u64 desc_vt = proc.read_or<u64>(desc, 0);
            if (!canonical_ptr(desc_vt)) continue;

            ff.found = true;
            ff.object = p;
            ff.buckets = bptr;
            ff.buckets_off = b_off;
            ff.mask_off = mask_off;
            // Detect sentinel-containing slot (registry + 0x8 in current builds).
            const u64 sentinel = read_u64(bucket_hdr);
            for (u32 eo = 0; eo < 0x18; eo += 8) {
                if (read_u64(buf + eo) == sentinel) { ff.end_off = eo; break; }
            }
            return true;
        }
    }
    return false;
}

bool find_fflags(Process& proc, LiveDataSection& live, FastFlagsInfo& ff) {
    std::unordered_set<u64> tried;
    for (const auto& [rva, val] : live.globals) {
        if (!tried.insert(val).second) continue;
        FastFlagsInfo tmp;
        if (probe_ff_registry(proc, val, tmp)) {
            tmp.global_rva = rva;
            ff = tmp;
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Live FakeDataModel / DataModel / Instance probing
// ---------------------------------------------------------------------------
struct FakeDataModelInfo {
    bool found = false;
    u32 global_rva = 0;
    u64 fake_base = 0;
    u32 data_model_off = 0x1F8;
    u64 data_model = 0;
    u32 class_descriptor_off = 0x18;
    u32 children_off = 0x70;
    u32 parent_off = 0x60;
    u32 rttr_vtable = 0;
};

bool is_datamodel_vtable(const RttiDatabase& rtti, u32 vt_rva) {
    for (const auto& vt : rtti.all_by_raw("DataModel@RBX@")) {
        if (vt.vtable_rva == vt_rva) return true;
    }
    return false;
}

bool find_fake_datamodel(Process& proc, const RttiDatabase& rtti, const ModuleInfo& exe,
                         LiveDataSection& live, const TaskSchedulerInfo& ts,
                         FakeDataModelInfo& out, u32 preferred_global = 0) {
    if (!ts.found) return false;

    // RenderJob points at a base subobject of the FakeDataModel allocation at +0x38.
    const JobInfo* render = nullptr;
    for (const auto& j : ts.jobs) {
        if (j.name == "RenderJob") { render = &j; break; }
    }
    if (!render) return false;
    const u64 p_fake8 = proc.read_or<u64>(render->a + 0x38, 0);
    if (!canonical_ptr(p_fake8)) return false;

    u8 buf[0x340]{};
    if (!proc.read(p_fake8, buf, sizeof(buf))) return false;

    // Find [DataModel vtable pointer][pointer to object with the same vtable] inside the
    // allocation near the expected tail. Multiple .data globals can hold this FakeDataModel
    // pointer; the canonical one is paired with a pointer to FakeDataModel+0x200, so prefer
    // that signature and then the lowest RVA.
    struct Candidate {
        u32 global_rva;
        u64 fake_base;
        u32 dm_off;
        u64 dm_ptr;
        u32 vt_rva;
        bool paired;
    };
    std::vector<Candidate> candidates;
    for (u32 o = 0x100; o + 0x18 <= sizeof(buf); o += 8) {
        const u64 vt_va = read_u64(buf + o);
        const u32 vt_rva = static_cast<u32>(vt_va - exe.base);
        if (vt_va < exe.base || !is_datamodel_vtable(rtti, vt_rva)) continue;
        const u64 dm_ptr = read_u64(buf + o + 8);
        if (!canonical_ptr(dm_ptr)) continue;
        const u64 dm_vt = proc.read_or<u64>(dm_ptr, 0);
        if (dm_vt != vt_va) continue;

        const u64 tail_q = read_u64(buf + o + 0x10);
        for (const auto& [rva, val] : live.globals) {
            if (val > p_fake8 || val + 0x20 < p_fake8) continue;
            const u32 dm_off = static_cast<u32>((p_fake8 + o + 8) - val);
            if (dm_off < 0x100 || dm_off > 0x800) continue;
            const u64 pair_q = proc.read_or<u64>(val + 8, 0);
            candidates.push_back({rva, val, dm_off, dm_ptr, vt_rva, pair_q == tail_q && tail_q != 0});
        }
    }
    if (candidates.empty()) return false;
    std::sort(candidates.begin(), candidates.end(),
              [preferred_global](const Candidate& a, const Candidate& b) {
                  const bool ap = preferred_global && a.global_rva == preferred_global;
                  const bool bp = preferred_global && b.global_rva == preferred_global;
                  if (ap != bp) return ap > bp;  // static guard global wins
                  if (a.paired != b.paired) return a.paired > b.paired;
                  return a.global_rva < b.global_rva;
              });
    const Candidate& best = candidates.front();
    out.found = true;
    out.global_rva = best.global_rva;
    out.fake_base = best.fake_base;
    out.data_model_off = best.dm_off;
    out.data_model = best.dm_ptr;
    out.rttr_vtable = best.vt_rva;

    // --- Instance layout detection on the live DataModel object.
    u64 dm = out.data_model;

    // ClassDescriptor: qword in the header pointing to a descriptor whose +8 is a C-string ptr.
    for (u32 off = 0x8; off <= 0x60; off += 8) {
        const u64 desc = proc.read_or<u64>(dm + off, 0);
        if (!canonical_ptr(desc)) continue;
        const u64 name_ptr = proc.read_or<u64>(desc + 8, 0);
        std::string name;
        if (proc.read_cstring(name_ptr, name) && name.size() >= 3 && name.size() <= 64) {
            out.class_descriptor_off = off;
            break;
        }
    }

    // Children container: qword in the Instance header pointing at a {begin,end,cap} triple
    // over 16-byte entries whose first qword is an Instance pointer.
    for (u32 off = 0x38; off <= 0x100; off += 8) {
        if (off == out.class_descriptor_off) continue;
        const u64 cont = proc.read_or<u64>(dm + off, 0);
        if (!canonical_ptr(cont)) continue;
        u64 hdr[3]{};
        if (!proc.read(cont, hdr, sizeof(hdr))) continue;
        const u64 begin = hdr[0], end = hdr[1], cap = hdr[2];
        if (!canonical_ptr(begin) || !canonical_ptr(end) || end < begin || end > cap) continue;
        const u64 diff = end - begin;
        if (diff == 0 || diff % 0x10 != 0 || diff > 0x2000) continue;
        const u64 count = diff / 0x10;
        int valid = 0;
        u64 first_child = 0;
        for (u64 i = 0; i < std::min<u64>(count, 5); ++i) {
            u64 entry[2]{};
            if (!proc.read(begin + i * 0x10, entry, sizeof(entry))) break;
            if (!canonical_ptr(entry[0])) continue;
            const u64 cdesc = proc.read_or<u64>(entry[0] + out.class_descriptor_off, 0);
            const u64 cname_ptr = proc.read_or<u64>(cdesc + 8, 0);
            std::string cname;
            if (proc.read_cstring(cname_ptr, cname)) {
                ++valid;
                if (!first_child) first_child = entry[0];
            }
        }
        if (valid >= 2) {
            out.children_off = off;
            // Parent: find offset in a child that points back to the DataModel.
            if (first_child) {
                for (u32 poff = 0x38; poff <= 0x90; poff += 8) {
                    if (proc.read_or<u64>(first_child + poff, 0) == dm) {
                        out.parent_off = poff;
                        break;
                    }
                }
            }
            break;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Data-shaped globals in .data
// ---------------------------------------------------------------------------
void detect_data_tables(const FlatImage& img, OffsetsResult& out) {
    const SectionInfo* data = img.section(".data");
    if (!data) return;
    const u64 begin = data->va;
    const u64 end = std::min<u64>(static_cast<u64>(data->va) + data->vsize, img.bytes.size());
    if (begin >= img.bytes.size()) return;
    const u8* base = img.bytes.data() + begin;
    const size_t len = static_cast<size_t>(end - begin);

    (void)base;
    (void)len;
    // Allocator size-class table (SizeOfClass): 8,16,24,32,40,48,56,64 as u32.
    {
        std::vector<u8> bytes;
        for (u32 v = 8; v <= 64; v += 8) {
            const u32 w = v;
            const u8* p = reinterpret_cast<const u8*>(&w);
            bytes.insert(bytes.end(), p, p + 4);
        }
        const auto hits = find_exact_bytes(img, data, bytes, 8);
        if (!hits.empty()) out.set("Memory.SizeOfClass", hits[0], "data-layout");
    }
    // Size-class map (ClassForSize): 0 x9, 1 x8, 2 x8...
    {
        std::vector<u8> bytes(9, 0);
        for (int k = 0; k < 8; ++k) bytes.push_back(1);
        for (int k = 0; k < 8; ++k) bytes.push_back(2);
        const auto hits = find_exact_bytes(img, data, bytes, 8);
        if (!hits.empty()) out.set("Memory.ClassForSize", hits[0], "data-layout");
    }
    // Signal tag storage (u32 tag table: 0x39,0x27,0x2A,0x20,0x2C,0x29).
    {
        static const u32 tags[] = {0x39, 0x27, 0x2A, 0x20, 0x2C, 0x29};
        std::vector<u8> bytes;
        for (u32 t : tags) {
            const u8* p = reinterpret_cast<const u8*>(&t);
            bytes.insert(bytes.end(), p, p + 4);
        }
        const auto hits = find_exact_bytes(img, data, bytes, 8);
        if (!hits.empty()) out.set("Requested.SignalTagStorage", hits[0], "data-layout");
    }

    // UseRbxTransportClient: a named flag entry { value, char* name, name_len } in .data whose
    // name pointer points at the literal "UseRbxTransportClient" in .rdata (value == 1).
    if (const auto* rdata = img.section(".rdata")) {
        const std::string needle = "UseRbxTransportClient";
        const u64 r0 = rdata->va;
        const u64 r1 = std::min<u64>(static_cast<u64>(rdata->va) + rdata->vsize, img.bytes.size());
        uint32_t str_rva = 0;
        for (u64 p = r0; p + needle.size() + 1 <= r1; ++p) {
            if (img.bytes[p + needle.size()] == 0 &&
                std::memcmp(img.bytes.data() + p, needle.data(), needle.size()) == 0) {
                str_rva = static_cast<u32>(p);
                break;
            }
        }
        if (str_rva) {
            const u64 str_va = img.image_base + str_rva;
            for (u64 p = begin + 8; p + 16 <= end; p += 8) {
                if (read_u64(img.bytes.data() + p) != str_va) continue;
                const u64 value = read_u64(img.bytes.data() + p - 8);
                const u64 name_len = read_u64(img.bytes.data() + p + 8);
                if (value <= 1 && name_len == needle.size()) {
                    out.set("Raknet.UseRbxTransportClient", p - 8, "data-pattern");
                    break;
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Non-RTTI vtable discovery via slot-0 method signature
// ---------------------------------------------------------------------------
void detect_method_anchor_tables(const FlatImage& img, OffsetsResult& out) {
    const SectionInfo* rdata = img.section(".rdata");
    if (!rdata) return;
    const u64 base = img.image_base;
    auto find_table = [&](const char* method_key, const char* out_key) {
        if (!out.has(method_key)) return;
        const u64 fn_va = base + out.value(method_key);
        u8 needle[8];
        std::memcpy(needle, &fn_va, 8);
        const u64 start = rdata->va;
        const u64 end = std::min<u64>(static_cast<u64>(rdata->va) + rdata->vsize, img.bytes.size());
        std::vector<u32> hits;
        for (u64 p = start; p + 8 <= end; p += 8) {
            if (std::memcmp(img.bytes.data() + p, needle, 8) == 0) hits.push_back(static_cast<u32>(p));
        }
        if (hits.size() == 1) out.set(out_key, hits[0], "method-anchor-table");
    };
    find_table("Vtbl.LuaAsyncSlot0", "Requested.LuaAsyncVtable");
    find_table("Vtbl.LuaSyncSlot0", "Requested.LuaSyncVtable");
}

}  // namespace

// ---------------------------------------------------------------------------
// Main scan
// ---------------------------------------------------------------------------
OffsetsResult scan_offsets(const OffsetScanContext& ctx) {
    const auto t0 = std::chrono::steady_clock::now();
    OffsetsResult out;
    out.version = ctx.version;
    if (!ctx.img) return out;
    const FlatImage& img = *ctx.img;
    out.set("ImageBase", img.image_base, "pe-header");

    prefill_layout_schema(out, img.timestamp);

    // RTTI database (scan if caller didn't provide one).
    RttiDatabase local_rtti;
    const RttiDatabase* rtti = ctx.rtti;
    if (!rtti) {
        local_rtti.scan(img);
        rtti = &local_rtti;
    }

    detect_structural_offsets(img, out);
    detect_print_offset(img, out);
    detect_identity_pointer(img, out);
    if (out.has("Misc.Print")) out.set("Misc.Printf", out.value("Misc.Print"), "alias");
    if (out.has("Luau.luaB_print")) out.set("Misc.PrintLua", out.value("Luau.luaB_print"), "alias");
    if (out.has("RobloxThread.GetLuaStateForInstance"))
        out.set("Misc.GetLuaStateForInstance", out.value("RobloxThread.GetLuaStateForInstance"), "alias");
    if (out.has("Signals.FireProximityPrompt"))
        out.set("Flags.FireProximityPrompt", out.value("Signals.FireProximityPrompt"), "alias");
    detect_rtti_values(*rtti, out);
    detect_raknet_tables(img, *rtti, out);
    detect_method_anchor_tables(img, out);
    detect_luau_and_guards(img, out);
    detect_structural_followups(img, out);
    detect_data_tables(img, out);
    detect_executor_extras(img, out);

    // Alias signal helpers that share code addresses.
    if (out.has("Signals.Connect")) out.set("Requested.InsertSignalNode", out.value("Signals.Connect"), "alias");
    if (out.has("Signals.ConnectionRelease"))
        out.set("Requested.ReleaseSignalNode", out.value("Signals.ConnectionRelease"), "alias");
    if (out.has("Flags.FireMouseClick")) out.set("Signals.FireLeftMouseClick", out.value("Flags.FireMouseClick"), "alias");

    // Live process probing.
    if (ctx.proc && ctx.proc->valid() && ctx.exe_mod) {
        const ModuleInfo& exe = *ctx.exe_mod;
        const SectionInfo* data_sec = img.section(".data");
        if (data_sec) {
            LiveDataSection live;
            std::vector<u8> data_bytes;
            if (read_live_section(*ctx.proc, exe, *data_sec, data_bytes)) {
                live.ok = true;
                live.va = data_sec->va;
                live.size = data_sec->vsize;
                live.bytes = std::move(data_bytes);
                live.globals.reserve(65536);
                for (size_t off = 0; off + 8 <= live.bytes.size(); off += 8) {
                    const u64 v = read_u64(live.bytes.data() + off);
                    if (!canonical_ptr(v)) continue;
                    // Skip pointers that land inside the exe image itself.
                    if (v >= exe.base && v < exe.base + exe.size) continue;
                    live.globals.emplace_back(live.va + static_cast<u32>(off), v);
                }
                detect_fvalues_live(*ctx.proc, img, exe, *data_sec, out);
                refine_identity_pointer_live(*ctx.proc, img, exe, out);
            }

            TaskSchedulerInfo ts;
            if (live.ok && find_task_scheduler(*ctx.proc, exe, *data_sec, live, ts)) {
                out.set("TaskScheduler.Pointer", ts.global_rva, "live-probe");
                out.set("TaskScheduler.JobStart", ts.job_start, "live-probe");
                out.set("TaskScheduler.JobEnd", ts.job_end, "live-probe");
                out.set("TaskScheduler.JobEntryStride", ts.job_stride, "live-probe");
                out.set("TaskScheduler.JobVtableStepSlot", 8, "live-probe");
                if (ts.frame_slot) out.set("TaskScheduler.FrameTimeSlot", ts.frame_slot, "live-probe");
                out.set("TaskScheduler.JobName0", ts.name_offset, "live-probe");
                if (ts.alt_name_offset) out.set("TaskScheduler.JobName1", ts.alt_name_offset, "live-probe");
            }

            FastFlagsInfo ff;
            if (live.ok && find_fflags(*ctx.proc, live, ff)) {
                out.set("FastFlags.Registry", ff.global_rva, "live-probe");
                out.set("FastFlags.RegistryBuckets", ff.buckets_off, "live-probe");
                out.set("FastFlags.RegistryMask", ff.mask_off, "live-probe");
                out.set("FastFlags.RegistryEnd", ff.end_off, "live-probe");
                out.set("FastFlags.BucketStride", ff.bucket_stride, "live-probe");
                out.set("FastFlags.NodeKey", ff.node_key_off, "live-probe");
                out.set("FastFlags.NodeNext", ff.node_next_off, "live-probe");
                out.set("FastFlags.NodeDescriptor", ff.node_descriptor_off, "live-probe");
                out.set("FastFlags.NodeKeyLength", ff.node_key_off + 0x10, "live-probe");
                out.set("FastFlags.NodeKeyCapacity", ff.node_key_off + 0x18, "live-probe");
                out.set("FastFlags.BucketTail", 0, "live-probe");
                out.set("FastFlags.BucketHead", 8, "live-probe");
            }

            // RakNet: locate the "Net Peer Send" job's RakPeer pointer and its
            // Network::Client base-subobject member from live objects.
            if (live.ok && ts.found && out.has("Raknet.PeerVTable")) {
                const u64 peer_vt_va = exe.base + out.value("Raknet.PeerVTable");
                const u64 peer_first = ctx.proc->read_or<u64>(peer_vt_va, 0);
                auto vt_matches_peer = [&](u64 vt) {
                    if (vt == peer_vt_va) return true;
                    if (!ctx.proc->is_canonical_user_ptr(vt)) return false;
                    return ctx.proc->read_or<u64>(vt, 0) == peer_first;
                };
                std::vector<u32> client_vts;
                std::vector<u64> client_slot0;
                for (const auto& cv : rtti->all_by_raw("?AVClient@Network@RBX@@")) {
                    client_vts.push_back(cv.vtable_rva);
                    client_slot0.push_back(ctx.proc->read_or<u64>(exe.base + cv.vtable_rva, 0));
                }
                for (const auto& j : ts.jobs) {
                    if (j.name != "Net Peer Send") continue;
                    u64 peer = 0;
                    u32 peer_off = 0;
                    for (u32 off = 0; off <= 0x400; off += 8) {
                        const u64 cand = ctx.proc->read_or<u64>(j.a + off, 0);
                        if (!ctx.proc->is_canonical_user_ptr(cand)) continue;
                        if (vt_matches_peer(ctx.proc->read_or<u64>(cand, 0))) {
                            peer = cand;
                            peer_off = off;
                            break;
                        }
                    }
                    if (!peer) continue;
                    out.set("Raknet.JobToPeerOff", peer_off, "live-probe");
                    if (!client_vts.empty()) {
                        for (u32 off = 0; off <= 0x4000; off += 8) {
                            const u64 cand = ctx.proc->read_or<u64>(peer + off, 0);
                            if (!ctx.proc->is_canonical_user_ptr(cand)) continue;
                            const u64 vt = ctx.proc->read_or<u64>(cand, 0);
                            size_t match = client_vts.size();
                            if (vt >= exe.base && vt < exe.base + exe.size) {
                                const u32 rva = static_cast<u32>(vt - exe.base);
                                auto it = std::find(client_vts.begin(), client_vts.end(), rva);
                                if (it != client_vts.end()) match = static_cast<size_t>(it - client_vts.begin());
                            } else if (ctx.proc->is_canonical_user_ptr(vt)) {
                                const u64 s0 = ctx.proc->read_or<u64>(vt, 0);
                                for (size_t k = 0; k < client_slot0.size(); ++k)
                                    if (client_slot0[k] && s0 == client_slot0[k]) { match = k; break; }
                            }
                            if (match < client_vts.size()) {
                                out.set("Raknet.PeerClientOff", off, "live-probe");
                                out.set("Raknet.ClientVTable", client_vts[match], "live-probe");
                                break;
                            }
                        }
                    }
                    break;
                }
            }

            FakeDataModelInfo fdm;
            const u32 preferred_fdm = out.has("Misc.FakeDatamodelPOINTER")
                                          ? static_cast<u32>(out.value("Misc.FakeDatamodelPOINTER"))
                                          : 0;
            if (live.ok && find_fake_datamodel(*ctx.proc, *rtti, exe, live, ts, fdm,
                                               preferred_fdm)) {
                out.set("Misc.FakeDatamodelPOINTER", fdm.global_rva, "live-probe");
                out.set("Misc.DataModel", fdm.data_model_off, "live-probe");
                out.set("Instance.ClassDescriptor", fdm.class_descriptor_off, "live-probe");
                out.set("Misc.Children", fdm.children_off, "live-probe");
                out.set("Misc.Parent", fdm.parent_off, "live-probe");
                out.set("Reflection.ClassDescriptor", out.value("Instance.ClassDescriptor"), "live-probe");
                out.set("Reflection.ClassName", 0x8, "live-probe");
            }
        }
    }

    // Network::Client receive slot: RakPeer dispatches popped packets with
    //   mov rcx, [rbx + PeerClientOff]; mov rax, [rcx]; mov rdx, rdi; mov rax, [rax + slot]; call ...
    if (out.has("Raknet.PeerClientOff")) {
        const SectionInfo* text = img.section(".text");
        if (text) {
            const u32 member = static_cast<u32>(out.value("Raknet.PeerClientOff"));
            const u64 p0 = text->va;
            const u64 p1 = std::min<u64>(static_cast<u64>(text->va) + text->vsize, img.bytes.size());
            for (u64 p = p0; p + 17 <= p1; ++p) {
                const u8* b = img.bytes.data() + p;
                if (b[0] != 0x48 || b[1] != 0x8B || b[2] != 0x8B) continue;
                u32 off = 0;
                std::memcpy(&off, b + 3, 4);
                if (off != member) continue;
                if (b[7] != 0x48 || b[8] != 0x8B || b[9] != 0x01) continue;
                if (b[10] != 0x48 || b[11] != 0x8B || b[12] != 0xD7) continue;
                if (b[13] != 0x48 || b[14] != 0x8B || b[15] != 0x40) continue;
                if (b[16] >= 0x80) continue;
                out.set("Raknet.ClientRecvSlot", static_cast<u64>(b[16]), "pattern");
                break;
            }
        }
    }

    // Record build-specific fields that could not be resolved so reports show them as missing
    // instead of silently omitting them.
    for (const char* key : {
             "Identity.IdentityPointer",
             "Reflection.SharedStringTag",
             "Events.FindDescriptor",
             "Flags.FireProximityPrompt",
         }) {
        out.mark_missing(key);
    }

    out.scan_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return out;
}

// ===========================================================================
// Header emission
// ===========================================================================
namespace {

struct Emit {
    const OffsetsResult& o;
    std::ostringstream ss;

    bool has(std::string_view key) const { return o.has(std::string(key)); }
    u64 val(std::string_view key, u64 fallback = 0) const { return o.value(std::string(key), fallback); }

    void line(const std::string& text) { ss << text << "\n"; }
    void blank() { ss << "\n"; }

    std::string reb_expr(std::string_view key) const {
        if (has(key)) return "REBASE(" + hex_val(val(key)) + ")";
        return "REBASE(0x0)";
    }
    void reb_field(const std::string& indent, std::string_view key, std::string_view name) {
        if (has(key)) {
            line(indent + "const uintptr_t " + std::string(name) + " = REBASE(" + hex_val(val(key)) + ");");
        } else {
            line(indent + "const uintptr_t " + std::string(name) + " = REBASE(0x0);  // NOT DETECTED");
        }
    }
    void reb_arr(const std::string& indent, std::string_view key, std::string_view name, int count) {
        std::string v = (has(key) ? "REBASE(" + hex_val(val(key)) + ")" : "REBASE(0x0)");
        std::string line_s = indent + "const uintptr_t " + std::string(name) + "[" + std::to_string(count) + "] = { " + v;
        for (int i = 1; i < count; ++i) line_s += ", 0";
        line_s += " };";
        if (!has(key)) line_s += "  // [0] NOT DETECTED";
        line(line_s);
    }
    void raw_hex(const std::string& indent, std::string_view key, std::string_view name, bool comment_if_missing = true) {
        if (has(key)) line(indent + "const uintptr_t " + std::string(name) + " = " + hex_val(val(key)) + ";");
        else line(indent + "const uintptr_t " + std::string(name) + " = 0;" + (comment_if_missing ? "  // NOT DETECTED" : ""));
    }
    void raw_dec(const std::string& indent, std::string_view key, std::string_view name, const char* suffix = "") {
        if (has(key)) line(indent + "const uintptr_t " + std::string(name) + " = " + std::to_string(val(key)) + suffix + ";");
        else line(indent + "const uintptr_t " + std::string(name) + " = 0;" + std::string(suffix) + "  // NOT DETECTED");
    }
    void raw_dec_int(const std::string& indent, std::string_view key, std::string_view name) {
        if (has(key)) line(indent + "const int       " + std::string(name) + " = " + std::to_string(val(key)) + ";");
        else line(indent + "const int       " + std::string(name) + " = 0;  // NOT DETECTED");
    }
    std::string raw_hex_expr(std::string_view key) const {
        return has(key) ? hex_val(val(key)) : "0";
    }
    std::string raw_dec_expr(std::string_view key) const {
        return has(key) ? std::to_string(val(key)) : "0";
    }
};

}  // namespace

bool write_offsets_header(const std::string& path, const OffsetsResult& r) {
    Emit e{r};
    auto& s = e.ss;

    // Header comment.
    s << "//  " << r.version << "\n";
    s << "//  dumped by rbx-offset-dumper\n";
    {
        char buf[64];
        snprintf(buf, sizeof(buf), "%.3f", r.scan_seconds);
        s << "//  dumped in " << buf << "s\n";
    }
    s << "\n";
    s << "#pragma once\n";
    s << "#include <cstdint>\n";
    s << "#include <cstddef>\n";
    s << "#include <vector>\n";
    s << "#include <initializer_list>\n";
    s << "#include <Windows.h>\n";
    s << "#include \"deff.hpp\"\n\n";
    s << "struct lua_State;\n\n";

    auto enc_macro = [&](const char* macro, const char* key) {
        const u64 slot = e.val(key, 0);
        if (slot >= 1 && slot <= 4) {
            s << "#define " << macro << " VMValue" << slot << "\n";
        } else {
            s << "// #define " << macro << " NOT DETECTED\n";
        }
    };
    enc_macro("PROTO_USERDATA_ENC", "Enc.PROTO_USERDATA");
    enc_macro("PROTO_SOURCE_ENC", "Enc.PROTO_SOURCE");
    enc_macro("PROTO_TYPEINFO_ENC", "Enc.PROTO_TYPEINFO");
    enc_macro("PROTO_DEBUGINSN_ENC", "Enc.PROTO_DEBUGINSN");
    enc_macro("PROTO_DEBUGNAME_ENC", "Enc.PROTO_DEBUGNAME");
    enc_macro("PROTO_ABSLINEINFO_ENC", "Enc.PROTO_ABSLINEINFO");
    enc_macro("PROTO_LINEINFO_ENC", "Enc.PROTO_LINEINFO");
    enc_macro("PROTO_LOCVARS_ENC", "Enc.PROTO_LOCVARS");
    enc_macro("PROTO_UPVALUES_ENC", "Enc.PROTO_UPVALUES");
    s << "\n";
    enc_macro("UDATA_META_ENC", "Enc.UDATA_META");
    enc_macro("TSTRING_HASH_ENC", "Enc.TSTRING_HASH");
    enc_macro("CLOSURE_CONT_ENC", "Enc.CLOSURE_CONT");
    enc_macro("LSTATE_STACKSIZE_ENC", "Enc.LSTATE_STACKSIZE");
    s << "\n";
    s << "#define REBASE(Offset) (reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)) + static_cast<uintptr_t>(Offset))\n\n";

    const std::string I = "    ";
    const std::string I2 = "        ";

    s << "namespace Offsets\n{\n";
    e.reb_field(I, "OpcodeLookupTable", "OpcodeLookupTable");

    // F9 developer-console print (variadic internal engine print) and Luau print().
    s << "\n";
    s << I << "// F9 developer console print: void Print(int type, const char* fmt, ...)\n";
    e.reb_field(I, "Misc.Print", "Print");
    s << I << "const uintptr_t Printf = Print;\n";
    s << I << "// Luau print() builtin\n";
    e.reb_field(I, "Misc.PrintLua", "PrintLua");
    s << "\n";

    // ---- Luau
    s << "    namespace Luau\n    {\n";
    e.reb_field(I2, "Luau.LuaNil", "LuaNil");
    e.reb_field(I2, "Luau.LuaDummy", "LuaDummy");
    s << I2 << "const uintptr_t LuaO_NilObject = Offsets::Luau::LuaNil;\n";
    s << I2 << "const uintptr_t LuaH_DummyNode = Offsets::Luau::LuaDummy;\n";
    e.reb_field(I2, "Luau.LuauExecute", "LuauExecute");
    e.reb_field(I2, "Luau.LuaDThrow", "LuaDThrow");
    e.reb_field(I2, "Luau.LuaVMLoad", "LuaVMLoad");
    e.reb_field(I2, "Luau.LuaRef", "LuaRef");
    e.reb_field(I2, "Luau.luaB_print", "luaB_print");
    e.reb_field(I2, "Luau.lua_newstate", "lua_newstate");
    e.reb_field(I2, "Luau.lua_resume", "lua_resume");
    e.reb_field(I2, "Luau.lua_createtable", "lua_createtable");
    e.reb_field(I2, "Luau.lua_error", "lua_error");
    e.reb_field(I2, "Luau.luaL_argerrorL", "luaL_argerrorL");
    e.reb_field(I2, "Luau.luaL_error", "luaL_error");
    e.reb_field(I2, "Luau.luaL_tolstring", "luaL_tolstring");
    s << I2 << "constexpr int   OpcodeMultiplierValue = " << e.val("Luau.OpcodeMultiplierValue", 227) << ";\n";
    s << I2 << "inline int      OpcodeMultiplier = OpcodeMultiplierValue;\n";
    s << I2 << "const uintptr_t CIProtoFlag = " << e.raw_hex_expr("Luau.CIProtoFlag") << ";\n";
    s << "    }\n\n";

    // ---- Task library (defer/spawn/delay/wait/cancel)
    s << "    namespace Task\n    {\n";
    e.reb_field(I2, "Task.defer", "defer");
    e.reb_field(I2, "Task.spawn", "spawn");
    e.reb_field(I2, "Task.delay", "delay");
    e.reb_field(I2, "Task.wait", "wait");
    e.reb_field(I2, "Task.cancel", "cancel");
    s << "    }\n\n";

    // ---- Miscellaneous
    s << "    namespace Miscellaneous\n    {\n";
    e.reb_field(I2, "Misc.FakeDatamodelPOINTER", "FakeDatamodelPOINTER");
    e.raw_hex(I2, "Misc.DataModel", "DataModel");
    e.raw_hex(I2, "Misc.ScriptContext", "ScriptContext");
    e.reb_field(I2, "Misc.GetScriptContext", "GetScriptContext");
    e.reb_field(I2, "Misc.GetLuaStateForInstance", "GetLuaStateForInstance");
    e.raw_hex(I2, "Misc.Children", "Children");
    e.raw_hex(I2, "Misc.Parent", "Parent");
    e.raw_hex(I2, "Misc.GameLoaded", "GameLoaded");
    e.raw_hex(I2, "Misc.IsLoaded", "IsLoaded");
    e.reb_arr(I2, "Misc.ScriptContextVtable0", "ScriptContextVTables", 3);
    s << "    }\n\n";

    // ---- Instances
    s << "    namespace Instances\n    {\n";
    e.reb_field(I2, "Instances.PushInstance", "PushInstance");
    e.reb_field(I2, "Instances.PushInstanceObject", "PushInstanceObject");
    s << "    }\n\n";

    // ---- Memory
    s << "    namespace Memory\n    {\n";
    e.reb_field(I2, "Memory.SizeOfClass", "SizeOfClass");
    e.reb_field(I2, "Memory.ClassForSize", "ClassForSize");
    s << "    }\n\n";

    // ---- TaskScheduler
    s << "    namespace TaskScheduler\n    {\n";
    e.reb_field(I2, "TaskScheduler.Pointer", "Pointer");
    e.raw_hex(I2, "TaskScheduler.FrameTimeSlot", "FrameTimeSlot");
    e.raw_hex(I2, "TaskScheduler.JobStart", "JobStart");
    e.raw_hex(I2, "TaskScheduler.JobEnd", "JobEnd");
    e.raw_hex(I2, "TaskScheduler.JobEntryStride", "JobEntryStride");
    s << I2 << "const uintptr_t JobNameOffsets[2] = { " << hex_val(e.val("TaskScheduler.JobName0", 0x18)) << ", "
      << hex_val(e.val("TaskScheduler.JobName1", 0xF8)) << " };\n";
    e.raw_hex(I2, "TaskScheduler.JobVtableStepSlot", "JobVtableStepSlot");
    s << "    }\n\n";

    // ---- Identity
    s << "    namespace Identity\n    {\n";
    e.reb_field(I2, "Identity.IdentityPointer", "IdentityPointer");
    e.reb_field(I2, "Identity.GetTlsPointer", "GetTlsPointer");
    e.reb_field(I2, "Identity.GetCapabilities", "GetCapabilities");
    e.raw_hex(I2, "Identity.TlsIdentity", "TlsIdentity");
    e.raw_hex(I2, "Identity.TlsCapabilities", "TlsCapabilities");
    e.raw_hex(I2, "Identity.TlsRecompute", "TlsRecompute");
    e.raw_hex(I2, "Identity.TlsEngineCapabilities", "TlsEngineCapabilities");
    e.raw_hex(I2, "Identity.ExtraSpaceShared", "ExtraSpaceShared");
    e.raw_hex(I2, "Identity.ExtraSpaceIdentity", "ExtraSpaceIdentity");
    e.raw_hex(I2, "Identity.ExtraSpaceCapabilities", "ExtraSpaceCapabilities");
    e.raw_hex(I2, "Identity.SharedScriptContext", "SharedScriptContext");
    s << I2 << "const uintptr_t ExtraSpaceSourcePtr = " << hex_val(e.val("Identity.ExtraSpaceSourcePtr", 0x90)) << ";\n";
    s << I2 << "const uintptr_t ExtraSpaceSourceControl = ExtraSpaceSourcePtr ? ExtraSpaceSourcePtr + 0x8 : 0;\n";
    s << I2 << "const uint64_t  RobloxScriptCapability = " << e.val("Identity.RobloxScriptCapability", 8) << "ULL;\n";
    s << I2 << "const uint64_t  FullCapabilities = " << hex_val(e.val("Identity.FullCapabilities", 0x203FFFFFFFFFFF3FULL)) << "ULL;\n";
    s << I2 << "const uint64_t  NamedCapabilities = " << hex_val(e.val("Identity.NamedCapabilities", 0x3FFFFFFFFFFF00ULL)) << "ULL;\n";
    s << "    }\n\n";

    // ---- GlobalState
    s << "    namespace GlobalState\n    {\n";
    e.raw_hex(I2, "GlobalState.Base", "Base");
    e.raw_hex(I2, "GlobalState.Stride", "Stride");
    e.raw_hex(I2, "GlobalState.Field", "Field");
    s << I2 << "const int       Count = " << e.val("GlobalState.Count", 2) << ";\n";
    s << I2 << "const int       Transform = " << e.val("GlobalState.Transform", 3) << ";\n";
    s << "    }\n\n";

    // ---- FastFlags
    s << "    namespace FastFlags\n    {\n";
    e.reb_field(I2, "FastFlags.Registry", "Registry");
    e.raw_hex(I2, "FastFlags.RegistryEnd", "RegistryEnd");
    e.raw_hex(I2, "FastFlags.RegistryBuckets", "RegistryBuckets");
    e.raw_hex(I2, "FastFlags.RegistryMask", "RegistryMask");
    e.raw_hex(I2, "FastFlags.NodeNext", "NodeNext");
    e.raw_hex(I2, "FastFlags.NodeKey", "NodeKey");
    e.raw_hex(I2, "FastFlags.NodeKeyLength", "NodeKeyLength");
    e.raw_hex(I2, "FastFlags.NodeKeyCapacity", "NodeKeyCapacity");
    e.raw_hex(I2, "FastFlags.NodeDescriptor", "NodeDescriptor");
    e.raw_hex(I2, "FastFlags.DescriptorStorage", "DescriptorStorage");
    e.raw_hex(I2, "FastFlags.BucketStride", "BucketStride");
    e.raw_hex(I2, "FastFlags.BucketTail", "BucketTail");
    e.raw_hex(I2, "FastFlags.BucketHead", "BucketHead");
    s << "\n";
    e.raw_hex(I2, "FastFlags.DescriptorSource", "DescriptorSource");
    e.raw_hex(I2, "FastFlags.DescriptorType", "DescriptorType");
    e.raw_hex(I2, "FastFlags.DescriptorCached", "DescriptorCached");
    s << "\n";
    s << I2 << "const std::uint32_t DescriptorTypeText = " << e.val("FastFlags.DescriptorTypeText", 2) << ";\n";
    s << I2 << "const std::uint32_t DescriptorTypeInt  = " << e.val("FastFlags.DescriptorTypeInt", 3) << ";\n";
    s << I2 << "const std::uint32_t DescriptorTypeBool = " << e.val("FastFlags.DescriptorTypeBool", 4) << ";\n";
    s << "    }\n\n";

    // ---- Reflection
    s << "    namespace Reflection\n    {\n";
    e.raw_hex(I2, "Reflection.ClassDescriptor", "ClassDescriptor");
    e.raw_hex(I2, "Reflection.ClassName", "ClassName");
    e.reb_field(I2, "Reflection.GetProperty", "GetProperty");
    e.reb_field(I2, "Reflection.GetPropertyData", "GetPropertyData");
    e.raw_hex(I2, "Reflection.PropertyName", "PropertyName");
    e.raw_hex(I2, "Reflection.PropertyTypeInfo", "PropertyTypeInfo");
    e.raw_hex(I2, "Reflection.PropertyGetSet", "PropertyGetSet");
    e.raw_hex(I2, "Reflection.PropertyBitFlags", "PropertyBitFlags");
    s << I2 << "const int       PropertyScriptableBit = " << e.val("Reflection.PropertyScriptableBit", 4) << ";\n";
    if (e.has("Reflection.SharedStringFlag"))
        s << I2 << "const uintptr_t SharedStringFlag = " << hex_val(e.val("Reflection.SharedStringFlag")) << ";\n";
    else
        s << I2 << "const uintptr_t SharedStringFlag = 0;  // NOT DETECTED\n";
    e.reb_field(I2, "Reflection.SharedStringTag", "SharedStringTag");
    e.raw_hex(I2, "Reflection.SharedStringData", "SharedStringData");
    e.raw_hex(I2, "Reflection.PropertyAccessorGetSlot", "PropertyAccessorGetSlot");
    e.raw_hex(I2, "Reflection.PropertyAccessorSetSlot", "PropertyAccessorSetSlot");
    e.raw_hex(I2, "Reflection.TypeId", "TypeId");
    s << I2 << "const int       SharedStringTypeId = " << e.val("Reflection.SharedStringTypeId", 63) << ";\n";
    e.raw_hex(I2, "Reflection.SharedStringProbeFirst", "SharedStringProbeFirst");
    e.raw_hex(I2, "Reflection.SharedStringProbeLast", "SharedStringProbeLast");
    s << "    }\n\n";

    // ---- StdString
    s << "    namespace StdString\n    {\n";
    e.raw_hex(I2, "StdString.Size", "Size");
    e.raw_hex(I2, "StdString.Capacity", "Capacity");
    s << I2 << "const size_t    SmallCapacity = " << e.val("StdString.SmallCapacity", 16) << ";\n";
    s << "    }\n\n";

    // ---- Events
    s << "    namespace Events\n    {\n";
    e.reb_field(I2, "Events.FindDescriptor", "FindDescriptor");
    e.raw_hex(I2, "Events.ClassDescriptorEventMap", "ClassDescriptorEventMap");
    e.raw_hex(I2, "Events.DescriptorName", "DescriptorName");
    e.raw_hex(I2, "Events.DescriptorOwner", "DescriptorOwner");
    e.raw_hex(I2, "Events.DescriptorMemberOffset", "DescriptorMemberOffset");
    e.raw_hex(I2, "Events.ConnectSlot", "ConnectSlot");
    e.raw_hex(I2, "Events.IsScriptableSlot", "IsScriptableSlot");
    s << I2 << "const char* const RemoteDescriptorType = \".?AV?$RemoteEventDesc@\";\n";
    s << "    }\n\n";

    // ---- Callbacks
    s << "    namespace Callbacks\n    {\n";
    e.reb_field(I2, "Callbacks.Assign", "Assign");
    e.raw_hex(I2, "Callbacks.DescriptorMemberOffset", "DescriptorMemberOffset");
    e.raw_hex(I2, "Callbacks.DescriptorMemberFunction", "DescriptorMemberFunction");
    e.raw_hex(I2, "Callbacks.Target", "Target");
    e.raw_hex(I2, "Callbacks.FunctorState", "FunctorState");
    e.raw_hex(I2, "Callbacks.StateThreadRef", "StateThreadRef");
    s << "    }\n\n";

    // ---- Connection
    s << "    namespace Connection\n    {\n";
    e.raw_hex(I2, "Connection.Invoke", "Invoke");
    e.raw_hex(I2, "Connection.Next", "Next");
    e.raw_hex(I2, "Connection.Prev", "Prev");
    e.raw_hex(I2, "Connection.Signal", "Signal");
    e.raw_hex(I2, "Connection.Destroy", "Destroy");
    e.raw_hex(I2, "Connection.Weaks", "Weaks");
    s << I2 << "const int       PrevFlagMask = " << e.val("Connection.PrevFlagMask", 7) << ";\n";
    s << I2 << "const int       DestroyFlagBit = " << e.val("Connection.DestroyFlagBit", 2) << ";\n";
    e.raw_hex(I2, "Connection.Slot", "Slot");
    e.raw_hex(I2, "Connection.SlotControl", "SlotControl");
    e.raw_hex(I2, "Connection.Size", "Size");
    e.raw_hex(I2, "Connection.SlotName", "SlotName");
    e.raw_hex(I2, "Connection.SlotThreadRef", "SlotThreadRef");
    e.raw_hex(I2, "Connection.SlotInvokeSlot", "SlotInvokeSlot");
    e.raw_hex(I2, "Connection.SlotCancelled", "SlotCancelled");
    e.raw_hex(I2, "Connection.SlotOnce", "SlotOnce");
    e.raw_hex(I2, "Connection.SlotConsumed", "SlotConsumed");
    e.raw_hex(I2, "Connection.SlotWaitingThread", "SlotWaitingThread");
    e.raw_hex(I2, "Connection.SlotKind", "SlotKind");
    e.raw_hex(I2, "Connection.SlotCallbackRef", "SlotCallbackRef");
    s << I2 << "const uint32_t  SlotKindCallback = " << e.val("Connection.SlotKindCallback", 1) << ";\n";
    s << "    }\n\n";

    // ---- Signals
    s << "    namespace Signals\n    {\n";
    e.reb_field(I2, "Signals.FireTouchInterest", "FireTouchInterest");
    e.reb_field(I2, "Signals.DisconnectConnect", "DisconnectConnect");
    e.reb_field(I2, "Signals.IterBegin", "IterBegin");
    e.reb_field(I2, "Signals.IterEnd", "IterEnd");
    e.reb_field(I2, "Signals.Connect", "Connect");
    e.reb_field(I2, "Signals.BodyInit", "BodyInit");
    e.reb_field(I2, "Signals.ConnectionRelease", "ConnectionRelease");
    e.raw_hex(I2, "Signals.ConnectionHead", "ConnectionHead");
    e.raw_hex(I2, "Signals.GuardMask", "GuardMask");
    e.raw_hex(I2, "Signals.IterGuard", "IterGuard");
    e.raw_hex(I2, "Signals.Weaks", "Weaks");
    e.raw_hex(I2, "Signals.IteratorCurrent", "IteratorCurrent");
    e.reb_field(I2, "Signals.SlotVtableLua", "SlotVtableLua");
    e.reb_field(I2, "Signals.SlotVtableLuaProtected", "SlotVtableLuaProtected");
    e.reb_field(I2, "Signals.SlotVtableWait", "SlotVtableWait");
    s << "    }\n\n";

    // ---- ThreadRef
    s << "    namespace ThreadRef\n    {\n";
    e.raw_hex(I2, "ThreadRef.Ref", "Ref");
    e.raw_hex(I2, "ThreadRef.Control", "Control");
    e.raw_hex(I2, "ThreadRef.Thread", "Thread");
    e.raw_hex(I2, "ThreadRef.ThreadRefId", "ThreadRefId");
    e.raw_hex(I2, "ThreadRef.ValueRefId", "ValueRefId");
    s << "    }\n\n";

    // ---- RenderStep
    s << "    namespace RenderStep\n    {\n";
    e.raw_hex(I2, "RenderStep.Bindings", "Bindings");
    e.raw_hex(I2, "RenderStep.BindingSize", "BindingSize");
    e.raw_hex(I2, "RenderStep.BindingName", "BindingName");
    e.raw_hex(I2, "RenderStep.BindingFunction", "BindingFunction");
    s << "    }\n\n";

    // ---- StdMap
    s << "    namespace StdMap\n    {\n";
    e.raw_hex(I2, "StdMap.Left", "Left");
    e.raw_hex(I2, "StdMap.Parent", "Parent");
    e.raw_hex(I2, "StdMap.Right", "Right");
    e.raw_hex(I2, "StdMap.IsNil", "IsNil");
    e.raw_hex(I2, "StdMap.Key", "Key");
    e.raw_hex(I2, "StdMap.Value", "Value");
    s << "    }\n\n";

    // ---- Requested
    s << "    namespace Requested\n    {\n";
    e.raw_hex(I2, "Requested.ClassMemberMap", "ClassMemberMap");
    e.raw_hex(I2, "Requested.ClassMembers", "ClassMembers");
    s << I2 << "const int       MemberKindCallback = " << e.val("Requested.MemberKindCallback", 4) << ";\n";
    e.raw_hex(I2, "Requested.ExecutionOwner", "ExecutionOwner");
    e.raw_hex(I2, "Requested.ParallelFlag", "ParallelFlag");
    e.raw_hex(I2, "Requested.TypeIdOffset", "TypeIdOffset");
    e.raw_hex(I2, "Requested.TypeName", "TypeName");
    s << I2 << "const int       KindInt = " << e.val("Requested.KindInt", 2) << ";\n";
    s << I2 << "const int       KindInt64 = " << e.val("Requested.KindInt64", 3) << ";\n";
    s << I2 << "const int       KindFloat = " << e.val("Requested.KindFloat", 4) << ";\n";
    s << I2 << "const int       KindDouble = " << e.val("Requested.KindDouble", 5) << ";\n";
    s << I2 << "const int       KindInstance = " << e.val("Requested.KindInstance", 8) << ";\n";
    e.raw_hex(I2, "Requested.DescriptorParameters", "DescriptorParameters");
    e.raw_hex(I2, "Requested.SourcePublishSlot", "SourcePublishSlot");
    e.raw_hex(I2, "Requested.CallbackAsynchronous", "CallbackAsynchronous");
    e.raw_hex(I2, "Requested.CallbackStorage", "CallbackStorage");
    e.reb_field(I2, "Requested.LuaAsyncVtable", "LuaAsyncVtable");
    e.reb_field(I2, "Requested.LuaSyncVtable", "LuaSyncVtable");
    e.raw_hex(I2, "Requested.FunctionManager", "FunctionManager");
    e.raw_hex(I2, "Requested.AsyncWrapperFunction", "AsyncWrapperFunction");
    e.reb_field(I2, "Requested.SignalDisconnect", "SignalDisconnect");
    e.reb_field(I2, "Requested.InsertSignalNode", "InsertSignalNode");
    e.reb_field(I2, "Requested.ReleaseSignalNode", "ReleaseSignalNode");
    e.reb_field(I2, "Requested.SignalTagStorage", "SignalTagStorage");
    e.reb_field(I2, "Requested.LockSignal", "LockSignal");
    e.reb_field(I2, "Requested.UnlockSignal", "UnlockSignal");
    e.raw_hex(I2, "Requested.ModuleGlobalState", "ModuleGlobalState");
    e.raw_hex(I2, "Requested.ModuleState", "ModuleState");
    e.raw_hex(I2, "Requested.ModuleSharedStates", "ModuleSharedStates");
    e.raw_hex(I2, "Requested.ScriptContextModules", "ScriptContextModules");
    e.raw_hex(I2, "Requested.ParentLocked", "ParentLocked");
    e.raw_hex(I2, "Requested.ParentLockedMask", "ParentLockedMask");
    e.reb_field(I2, "Requested.ReadVariant", "ReadVariant");
    e.reb_field(I2, "Requested.PushVariant", "PushVariant");
    e.raw_hex(I2, "Requested.VariantOperations", "VariantOperations");
    e.raw_hex(I2, "Requested.VariantData", "VariantData");
    e.raw_hex(I2, "Requested.VariantDestroySlot", "VariantDestroySlot");
    e.raw_hex(I2, "Requested.VariantSize", "VariantSize");
    e.raw_hex(I2, "Requested.VmOwner", "VmOwner");
    e.raw_hex(I2, "Requested.VmState", "VmState");
    e.raw_hex(I2, "Requested.ActorVm", "ActorVm");
    e.raw_hex(I2, "Requested.SharedScriptVmState", "SharedScriptVmState");
    e.raw_hex(I2, "Requested.LiveThread", "LiveThread");
    e.raw_hex(I2, "Requested.Pool", "Pool");
    e.raw_hex(I2, "Requested.PoolStride", "PoolStride");
    e.raw_hex(I2, "Requested.Guard", "Guard");
    e.raw_hex(I2, "Requested.QueueOffset", "QueueOffset");
    e.reb_field(I2, "Requested.CreateThreadRef", "CreateThreadRef");
    e.reb_field(I2, "Requested.LockThreadRef", "LockThreadRef");
    e.reb_field(I2, "Requested.DestroyThreadRef", "DestroyThreadRef");
    e.reb_field(I2, "Requested.QueueParallel", "QueueParallel");
    e.reb_field(I2, "Requested.GetVm", "GetVm");
    s << "    }\n\n";

    // ---- Scripts
    s << "    namespace Scripts\n    {\n";
    e.raw_hex(I2, "Scripts.RequireBypass", "RequireBypass");
    e.raw_hex(I2, "Scripts.LocalScriptByteCode", "LocalScriptByteCode");
    e.raw_hex(I2, "Scripts.ModuleScriptByteCode", "ModuleScriptByteCode");
    e.raw_hex(I2, "Scripts.LocalScriptProtectedString", "LocalScriptProtectedString");
    e.raw_hex(I2, "Scripts.ModuleScriptProtectedString", "ModuleScriptProtectedString");
    e.reb_field(I2, "Scripts.GetHash", "GetHash");
    s << "    }\n\n";

    // ---- BytecodeOffset
    s << "    namespace BytecodeOffset\n    {\n";
    e.raw_hex(I2, "BytecodeOffset.Pointer", "Pointer");
    e.raw_hex(I2, "BytecodeOffset.Size", "Size");
    e.raw_hex(I2, "BytecodeOffset.SweepFirst", "SweepFirst");
    e.raw_hex(I2, "BytecodeOffset.SweepLast", "SweepLast");
    e.raw_hex(I2, "BytecodeOffset.ChaseFirst", "ChaseFirst");
    e.raw_hex(I2, "BytecodeOffset.ChaseLast", "ChaseLast");
    e.raw_hex(I2, "BytecodeOffset.ChaseStride", "ChaseStride");
    s << "    }\n\n";

    // ---- Primitive
    s << "    namespace Primitive\n    {\n";
    e.raw_hex(I2, "Primitive.Part", "Part");
    e.raw_hex(I2, "Primitive.World", "World");
    e.raw_hex(I2, "Primitive.Owner", "Owner");
    e.raw_hex(I2, "Primitive.OwnerBias", "OwnerBias");
    e.raw_hex(I2, "Primitive.ProbeFirst", "ProbeFirst");
    e.raw_hex(I2, "Primitive.ProbeLast", "ProbeLast");
    s << "    }\n\n";

    // ---- Flags
    s << "    namespace Flags\n    {\n";
    e.reb_field(I2, "Flags.FireMouseClick", "FireMouseClick");
    e.reb_field(I2, "Flags.FireRightMouseClick", "FireRightMouseClick");
    e.reb_field(I2, "Flags.FireProximityPrompt", "FireProximityPrompt");
    e.reb_field(I2, "Flags.FireMouseHoverEnter", "FireMouseHoverEnter");
    e.reb_field(I2, "Flags.FireMouseHoverLeave", "FireMouseHoverLeave");
    s << "    }\n\n";

    // ---- Raknet
    s << "    namespace Raknet\n    {\n";
    s << I2 << "inline std::vector<uint8_t> Bytes(size_t n, std::initializer_list<uint8_t> b) { return std::vector<uint8_t>(b.begin(), b.begin() + (n < b.size() ? n : b.size())); }\n";
    s << I2 << "const uintptr_t PeTimeStamp           = " << hex_val(e.val("Raknet.PeTimeStamp", 0)) << ";\n";
    e.reb_field(I2, "Raknet.SendRaw", "SendRaw");
    e.reb_field(I2, "Raknet.SendStream", "SendStream");
    e.reb_field(I2, "Raknet.SendShared", "SendShared");
    e.reb_field(I2, "Raknet.ReceivePop", "ReceivePop");
    e.reb_field(I2, "Raknet.SerializePing", "SerializePing");
    e.reb_field(I2, "Raknet.UseRbxTransportClient", "UseRbxTransportClient");
    if (e.has("Raknet.TransportRegistration"))
        s << I2 << "const uintptr_t TransportRegistration = " << hex_val(e.val("Raknet.TransportRegistration")) << ";\n";
    else
        s << I2 << "const uintptr_t TransportRegistration = 0;  // NOT DETECTED\n";
    e.raw_hex(I2, "Raknet.AbstractStreamData", "AbstractStreamData");
    e.raw_hex(I2, "Raknet.AbstractStreamSize", "AbstractStreamSize");
    e.raw_hex(I2, "Raknet.PacketLength", "PacketLength");
    e.raw_hex(I2, "Raknet.PacketData", "PacketData");
    s << I2 << "const size_t    AddressSize           = " << e.val("Raknet.AddressSize", 48) << ";\n";
    s << I2 << "const std::vector<uint8_t> SerializeEntry = Bytes(22, { 72, 137, 84, 36, 16, 72, 137, 76, 36, 8, 85, 83, 86, 87, 65, 84, 65, 85, 65, 86, 65, 87 });\n";
    s << I2 << "const std::vector<uint8_t> RawEntry       = Bytes(17, { 64, 83, 85, 87, 65, 84, 65, 86, 65, 87, 72, 129, 236, 184, 0, 0, 0 });\n";
    s << I2 << "const std::vector<uint8_t> StreamEntry    = Bytes(17, { 64, 83, 65, 84, 65, 85, 65, 86, 65, 87, 72, 129, 236, 192, 0, 0, 0 });\n";
    s << I2 << "const std::vector<uint8_t> SharedEntry    = Bytes(18, { 64, 83, 86, 65, 84, 65, 85, 65, 86, 65, 87, 72, 129, 236, 184, 0, 0, 0 });\n";
    s << I2 << "const std::vector<uint8_t> ReceiveEntry   = Bytes(22, { 64, 83, 86, 72, 131, 236, 56, 72, 137, 124, 36, 104, 72, 141, 177, 32, 8, 0, 0, 72, 139, 249 });\n";
    s << "    }\n\n";

    // ---- Guards
    s << "    namespace Guards\n    {\n";
    e.reb_field(I2, "Guards.FreeBlockFault", "FreeBlockFault");
    e.raw_hex(I2, "Guards.FreeBlockFrame", "FreeBlockFrame");
    e.reb_field(I2, "Guards.VmDefaultCaseA", "VmDefaultCaseA");
    e.reb_field(I2, "Guards.VmDefaultCaseB", "VmDefaultCaseB");
    s << I2 << "const uint8_t   VmStateRegA    = " << e.val("Guards.VmStateRegA", 12) << ";\n";
    s << I2 << "const uint8_t   VmPcRegA       = " << e.val("Guards.VmPcRegA", 15) << ";\n";
    s << I2 << "const uint8_t   VmStateRegB    = " << e.val("Guards.VmStateRegB", 12) << ";\n";
    s << I2 << "const uint8_t   VmPcRegB       = " << e.val("Guards.VmPcRegB", 15) << ";\n";
    e.reb_field(I2, "Guards.ResumeSite", "ResumeSite");
    e.reb_field(I2, "Guards.ResumeSkip", "ResumeSkip");
    e.reb_field(I2, "Guards.ResumeContinue", "ResumeContinue");
    s << I2 << "const size_t    ResumeCmpSize  = " << e.val("Guards.ResumeCmpSize", 7) << ";\n";
    s << I2 << "const std::vector<uint8_t> VmDefaultCaseBytes = { 0xB9, 0x25, 0x00, 0x00, 0x00, 0xCD, 0x29 };\n";
    s << I2 << "const std::vector<uint8_t> ResumeCheckBytes   = { 0x80, 0xB8, 0xA0, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x85 };\n";
    s << "    }\n";
    s << "}\n\n";

    // ---- Roblox wrapper namespace
    s << "namespace Roblox\n{\n";
    s << "    using luaD_throw = void(__fastcall*)(lua_State*, int);\n";
    s << "    inline luaD_throw LuaD_Throw = reinterpret_cast<luaD_throw>(Offsets::Luau::LuaDThrow);\n\n";
    s << "    inline void Luau_Execute(lua_State* L)\n    {\n";
    s << "        using Luau_Execute_t = void(__fastcall*)(lua_State*);\n";
    s << "        reinterpret_cast<Luau_Execute_t>(Offsets::Luau::LuauExecute)(L);\n    }\n\n";
    s << "    using luavmload = int(__fastcall*)(lua_State*, void* bytecodeString, const char* chunkName, int env);\n";
    s << "    inline luavmload LuaVMLoad = reinterpret_cast<luavmload>(Offsets::Luau::LuaVMLoad);\n\n";
    s << "    using scriptgethash = void*(__fastcall*)(void* script, void* outString);\n";
    s << "    inline scriptgethash ScriptGetHash = reinterpret_cast<scriptgethash>(Offsets::Scripts::GetHash);\n\n";
    s << "    using firetouchinterest = void(__fastcall*)(void* world, void* primitiveA, void* primitiveB, uint8_t flag, bool begin);\n";
    s << "    inline firetouchinterest FireTouchInterest = reinterpret_cast<firetouchinterest>(Offsets::Signals::FireTouchInterest);\n\n";
    s << "    using fireclickdetector = void(__fastcall*)(void* clickDetector, float distance, void* player);\n";
    s << "    inline fireclickdetector FireClickDetector = reinterpret_cast<fireclickdetector>(Offsets::Flags::FireMouseClick);\n";
    s << "    inline fireclickdetector FireRightClickDetector = reinterpret_cast<fireclickdetector>(Offsets::Flags::FireRightMouseClick);\n\n";
    s << "    using fireproximityprompt = void(__fastcall*)(void* proximityPrompt);\n";
    s << "    inline fireproximityprompt FireProximityPrompt = reinterpret_cast<fireproximityprompt>(Offsets::Flags::FireProximityPrompt);\n\n";
    s << "    using firemousehover = void(__fastcall*)(void* clickDetector, void* playerRef);\n";
    s << "    inline firemousehover FireMouseHoverEnter = reinterpret_cast<firemousehover>(Offsets::Flags::FireMouseHoverEnter);\n";
    s << "    inline firemousehover FireMouseHoverLeave = reinterpret_cast<firemousehover>(Offsets::Flags::FireMouseHoverLeave);\n\n";
    s << "    using findeventdescriptor = void*(__fastcall*)(void* classDescriptor, const void* eventName);\n";
    s << "    inline findeventdescriptor FindEventDescriptor = reinterpret_cast<findeventdescriptor>(Offsets::Events::FindDescriptor);\n\n";
    s << "    using luaref = int(__fastcall*)(lua_State*, int index);\n";
    s << "    inline luaref LuaRef = reinterpret_cast<luaref>(Offsets::Luau::LuaRef);\n\n";
    s << "    using getcapabilities = uint64_t(__fastcall*)(const int* identity);\n";
    s << "    inline getcapabilities GetCapabilities = reinterpret_cast<getcapabilities>(Offsets::Identity::GetCapabilities);\n\n";
    s << "    using rbx_print = void(__fastcall*)(int type, const char* fmt, ...);\n";
    s << "    inline rbx_print Print = reinterpret_cast<rbx_print>(Offsets::Print);\n";
    s << "    inline rbx_print Printf = Print;\n";
    s << "    using luaB_print_t = int(__fastcall*)(lua_State* L);\n";
    s << "    inline luaB_print_t LuaB_Print = reinterpret_cast<luaB_print_t>(Offsets::Luau::luaB_print);\n\n";
    s << "    using get_lua_state_for_instance_t = lua_State*(__fastcall*)(void* instance, void* outA, void* outB);\n";
    s << "    inline get_lua_state_for_instance_t GetLuaStateForInstance = reinterpret_cast<get_lua_state_for_instance_t>(Offsets::Miscellaneous::GetLuaStateForInstance);\n";
    s << "}\n";

    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    const std::string text = s.str();
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    return static_cast<bool>(out);
}

bool write_offsets_json(const std::string& path, const OffsetsResult& r) {
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    auto esc = [](const std::string& in) {
        std::string o;
        for (char c : in) {
            if (c == '\\' || c == '"') { o.push_back('\\'); o.push_back(c); }
            else if (c == '\n') o += "\\n";
            else o.push_back(c);
        }
        return o;
    };
    out << "{\n";
    out << "  \"version\": \"" << esc(r.version) << "\",\n";
    out << "  \"scan_seconds\": " << std::fixed << std::setprecision(3) << r.scan_seconds << ",\n";
    out << "  \"fields\": {\n";
    size_t i = 0;
    for (const auto& [key, v] : r.fields) {
        out << "    \"" << esc(key) << "\": { \"value\": \"0x" << std::uppercase << std::hex << v.value
            << "\", \"found\": " << (v.found ? "true" : "false") << ", \"source\": \"" << esc(v.source) << "\" }";
        if (++i != r.fields.size()) out << ",";
        out << "\n";
    }
    out << "  }\n}\n";
    return static_cast<bool>(out);
}

std::string format_offsets_report(const OffsetsResult& r) {
    std::ostringstream ss;
    ss << "Roblox offset scan report\n";
    ss << "Version: " << r.version << "\n";
    ss << "Elapsed: " << std::fixed << std::setprecision(3) << r.scan_seconds << "s\n\n";
    int found = 0, missing = 0;
    for (const auto& [key, v] : r.fields) {
        if (v.found) ++found; else ++missing;
        ss << (v.found ? "[+] " : "[!] ") << std::left << std::setw(42) << key << " = 0x"
           << std::hex << std::uppercase << v.value << std::dec << "  (" << v.source << ")\n";
    }
    ss << "\n" << found << " fields resolved, " << missing << " unresolved.\n";
    return ss.str();
}

}  // namespace rbx
