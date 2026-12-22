#include "../vm/api.hpp"
#include "../vm/call_helpers.hpp"
#include "../logging/logging.hpp"
#include "roblox.hpp"
#include "reflection.hpp"
#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

using namespace RBXVM;

namespace {

bool SigReadByte(uint64_t addr, uint8_t& out) {
    out = 0;
    if (addr < 0x10000) return false;
    __try { out = *(volatile uint8_t*)addr; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool SigWriteByte(uint64_t addr, uint8_t val) {
    if (addr < 0x10000) return false;
    __try { *(volatile uint8_t*)addr = val; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool SigWriteU64(uint64_t addr, uint64_t val) {
    if (addr < 0x10000) return false;
    __try { *(volatile uint64_t*)addr = val; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool SignalUdataInfo(const TValue* tv, uint64_t& bindingOut) {
    bindingOut = 0;
    if (!tv || tv->tt != TT_USERDATA || tv->val < 0x10000) return false;
    uint32_t len = 0;
    uint8_t tag = 0;
    __try {
        len = *(volatile uint32_t*)(tv->val + 0x04);
        tag = *(volatile uint8_t*)(tv->val + 0x03);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    if (len != 40 || tag != 0x39) return false;
    bindingOut = SafeRd64(tv->val + 0x10);
    return bindingOut > 0x10000;
}

bool ConnectionUdataNode(const TValue* tv, uint64_t& nodeOut) {
    nodeOut = 0;
    if (!tv || tv->tt != TT_USERDATA || tv->val < 0x10000) return false;
    uint32_t len = 0;
    __try { len = *(volatile uint32_t*)(tv->val + 0x04); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    if (len != 0x18) return false;
    nodeOut = SafeRd64(tv->val + 0x10);
    return nodeOut > 0x10000;
}

bool NodeInGraph(uint64_t graph, uint64_t node) {
    if (graph < 0x10000 || node < 0x10000) return false;
    uint64_t cur = SafeRd64(graph + R::SignalConnectionHead);
    for (int i = 0; i < 16384 && cur > 0x10000; ++i) {
        if (cur == node) return true;
        uint64_t next = SafeRd64(cur + R::ConnNext);
        if (next == cur) break;
        cur = next;
    }
    return false;
}

TValue PushKeyTValue(const char* s) {
    PushString(s);
    return *(TValue*)(LTop() - 16);
}

std::string SignalEventName(uint64_t desc) {
    uint64_t nameObj = SafeRd64(desc + 0x08);
    if (nameObj < 0x10000) return "";
    return Reflection::ReadNativeString(nameObj);
}

std::string InstanceClassName(uint64_t inst) {
    uint64_t cls = SafeRd64(inst + Instance::ClassDescriptor);
    if (cls < 0x10000) return "";
    uint64_t nameObj = SafeRd64(cls + 0x08);
    if (nameObj < 0x10000) return "";
    return Reflection::ReadNativeString(nameObj);
}

} // namespace

// __ns_signal_info(sig) -> instance, eventName, className
int __fastcall fn_ns_signal_info(void*) {
    TValue* sigArg = Arg(1);
    uint64_t binding = 0;
    if (!SignalUdataInfo(sigArg, binding)) return RaiseLuaError("expected RBXScriptSignal");
    uint64_t desc = SafeRd64(binding);
    if (desc < 0x10000) LRET(tvNil());
    std::string eventName = SignalEventName(desc);
    uint64_t sharedPtr = binding + 0x18;
    uint64_t inst = SafeRd64(sharedPtr);
    if (inst < 0x10000) LRET(tvNil());
    std::string className = InstanceClassName(inst);
    uint64_t L = CurL();
    EnsureLuaStack(L, 16);
    uint64_t before = LTop();
    if (!PushInstanceFromSharedPtr((const void*)sharedPtr)) LRET(tvNil());
    uint64_t after = LTop();
    if (after < before + 16) LRET(tvNil());
    TValue instTv = *(TValue*)(after - 16);
    PushString(eventName);
    PushString(className);
    return 3;
}

int __fastcall fn_ns_conn_scan(void*) {
    TValue* sigArg = Arg(1);
    TValue* probeArg = Arg(2);
    uint64_t binding = 0;
    if (!SignalUdataInfo(sigArg, binding)) return RaiseLuaError("expected RBXScriptSignal");
    uint64_t probeNode = 0;
    if (!ConnectionUdataNode(probeArg, probeNode)) return RaiseLuaError("internal signal probe failed");
    uint64_t graph = SafeRd64(probeNode + R::ConnSignal);
    if (graph < 0x10000) return RaiseLuaError("signal graph unavailable");
    uint64_t curGlobal = SafeRd64(CurL() + 0x20);
    uint64_t luaVt = g_exe + R::SlotVtableLua;
    uint64_t luaProtVt = g_exe + R::SlotVtableLuaProtected;
    uint64_t waitVt = g_exe + R::SlotVtableWait;

    size_t baseMark = TopOff();
    TValue kNode = PushKeyTValue("node");
    TValue kSlot = PushKeyTValue("slot");
    TValue kGraph = PushKeyTValue("graph");
    TValue kKind = PushKeyTValue("kind");
    TValue kLua = PushKeyTValue("lua");
    TValue kForeign = PushKeyTValue("foreign");
    TValue kEnabled = PushKeyTValue("enabled");
    TValue kOnce = PushKeyTValue("once");
    TValue kConsumed = PushKeyTValue("consumed");
    TValue kThreadRef = PushKeyTValue("threadRef");
    TValue kValueRef = PushKeyTValue("valueRef");

    std::vector<TValue> records;
    std::vector<TValue> recArgs;
    uint64_t node = SafeRd64(graph + R::SignalConnectionHead);
    int guard = 0;
    while (node > 0x10000 && guard++ < 4096) {
        uint64_t nextNode = SafeRd64(node + R::ConnNext);
        if (node == probeNode) {
            if (nextNode == node) break;
            node = nextNode;
            continue;
        }
        uint64_t slot = SafeRd64(node + R::ConnSlot);
        if (slot > 0x10000) {
            uint64_t vtable = SafeRd64(slot);
            bool isLua = (vtable == luaVt || vtable == luaProtVt);
            bool isWait = (vtable == waitVt);
            int kind = isLua ? 0 : (isWait ? 1 : 2);
            uint8_t cancelled = 0, once = 0, consumed = 0;
            if (!isWait) {
                SigReadByte(slot + R::SlotCancelled, cancelled);
                SigReadByte(slot + R::SlotOnce, once);
                SigReadByte(slot + R::SlotConsumed, consumed);
            }
            uint64_t liveRef = 0;
            if (isLua) liveRef = SafeRd64(slot + R::SlotCallbackRef);
            else if (isWait) liveRef = SafeRd64(slot + R::SlotWaitingThread);
            uint32_t threadRef = 0, valueRef = 0;
            uint64_t threadState = 0;
            bool luaConn = false;
            bool foreign = true;
            if (liveRef > 0x10000) {
                threadState = SafeRd64(liveRef + 0x28);
                uint64_t packed = SafeRd64(liveRef + 0x30);
                threadRef = (uint32_t)(packed & 0xFFFFFFFFULL);
                valueRef = (uint32_t)(packed >> 32);
                if (threadState > 0x10000) {
                    uint64_t tg = SafeRd64(threadState + 0x20);
                    luaConn = (isLua || isWait);
                    foreign = !(tg > 0x10000 && curGlobal > 0x10000 && tg == curGlobal);
                }
            }
            // Wait slots use a different layout (the parked-wait flag occupies
            // the byte that is the cancellation flag on Lua callback slots).
            // A waiting connection is live while its parked Lua thread ref is
            // present; its Enabled property reflects that instead.
            bool enabled = isWait ? (liveRef > 0x10000) : ((cancelled == 0) && (consumed == 0));

            EnsureLuaStack(CurL(), 64);
            std::vector<TValue> kv = {
                kNode, tvNum((double)node),
                kSlot, tvNum((double)slot),
                kGraph, tvNum((double)graph),
                kKind, tvNum((double)kind),
                kLua, tvBool(luaConn),
                kForeign, tvBool(foreign),
                kEnabled, tvBool(enabled),
                kOnce, tvBool(once != 0),
                kConsumed, tvBool(consumed != 0),
                kThreadRef, tvNum((double)threadRef),
                kValueRef, tvNum((double)valueRef),
            };
            std::vector<TValue> rr;
            if (CallHelper("table_build", kv, rr) && !rr.empty() && rr[0].tt == TT_TABLE) {
                PushTV(rr[0]);
                records.push_back(rr[0]);
            }
        }
        if (nextNode == node) break;
        node = nextNode;
    }

    EnsureLuaStack(CurL(), 64);
    std::vector<TValue> hargs;
    hargs.reserve(records.size() + 1);
    hargs.push_back(tvNum((double)records.size()));
    for (auto& r : records) hargs.push_back(r);
    std::vector<TValue> out;
    bool ok = CallHelper("list_build", hargs, out) && !out.empty() && out[0].tt == TT_TABLE;
    TValue table = ok ? out[0] : tvNil();
    RestoreTopOff(baseMark);
    PushTV(table);
    return 1;
}

int __fastcall fn_ns_signal_args(void*) {
    TValue* sigArg = Arg(1);
    uint64_t binding = 0;
    if (!SignalUdataInfo(sigArg, binding)) return RaiseLuaError("expected RBXScriptSignal");
    uint64_t desc = SafeRd64(binding);
    if (desc < 0x10000) return RaiseLuaError("invalid signal descriptor");
    uint64_t begin = SafeRd64(desc + R::DescriptorParameters);
    uint64_t end = SafeRd64(desc + R::DescriptorParameters + 8);
    uint64_t cap = SafeRd64(desc + R::DescriptorParameters + 16);
    if (end < begin || end > cap || begin < 0x10000 || ((end - begin) % 0x70) != 0 || (end - begin) / 0x70 > 64) {
        std::vector<TValue> rr;
        if (CallHelper("table_build", {}, rr) && !rr.empty()) LRET(rr[0]);
        LRET(tvNil());
    }
    size_t count = (size_t)((end - begin) / 0x70);
    size_t mark = TopOff();
    TValue kName = PushKeyTValue("Name");
    TValue kType = PushKeyTValue("Type");
    std::vector<TValue> recs;
    for (size_t i = 0; i < count; ++i) {
        uint64_t param = begin + i * 0x70;
        uint64_t nameObj = SafeRd64(param + 0x00);
        uint64_t typeInfo = SafeRd64(param + 0x08);
        std::string name = nameObj > 0x10000 ? Reflection::ReadNativeString(nameObj) : std::string();
        std::string typeName;
        if (typeInfo > 0x10000) {
            uint64_t typeNameObj = SafeRd64(typeInfo + R::TypeName);
            if (typeNameObj > 0x10000) typeName = Reflection::ReadNativeString(typeNameObj);
        }
        if (name.empty()) name = "arg" + std::to_string(i + 1);
        if (typeName.empty()) typeName = "unknown";
        EnsureLuaStack(CurL(), 32);
        PushString(name);
        TValue nameTv = *(TValue*)(LTop() - 16);
        PushString(typeName);
        TValue typeTv = *(TValue*)(LTop() - 16);
        std::vector<TValue> kv = { kName, nameTv, kType, typeTv };
        std::vector<TValue> rr;
        if (CallHelper("table_build", kv, rr) && !rr.empty() && rr[0].tt == TT_TABLE) {
            PushTV(rr[0]);
            recs.push_back(rr[0]);
        }
    }
    EnsureLuaStack(CurL(), 32);
    std::vector<TValue> hargs;
    hargs.push_back(tvNum((double)recs.size()));
    for (auto& r : recs) hargs.push_back(r);
    std::vector<TValue> out;
    bool ok = CallHelper("list_build", hargs, out) && !out.empty() && out[0].tt == TT_TABLE;
    TValue table = ok ? out[0] : tvNil();
    RestoreTopOff(mark);
    PushTV(table);
    return 1;
}

int __fastcall fn_ns_conn_action(void*) {
    uint64_t node = 0, graph = 0, slot = 0;
    double actionD = 0;
    if (TValue* a = Arg(1)) { if (a->tt == TT_NUMBER) { double d; memcpy(&d, &a->val, 8); node = (uint64_t)d; } }
    if (TValue* a = Arg(2)) { if (a->tt == TT_NUMBER) { double d; memcpy(&d, &a->val, 8); graph = (uint64_t)d; } }
    if (TValue* a = Arg(3)) { if (a->tt == TT_NUMBER) { double d; memcpy(&d, &a->val, 8); slot = (uint64_t)d; } }
    if (TValue* a = Arg(4)) { if (a->tt == TT_NUMBER) { memcpy(&actionD, &a->val, 8); } }
    int action = (int)actionD;
    if (node < 0x10000 || slot < 0x10000) LRET(tvBool(false));
    if (!NodeInGraph(graph, node)) {
        if (action == 5) LRET(tvBool(false));
        LRET(tvBool(false));
    }
    if (action == 5) {
        if (SafeRd64(slot) == g_exe + R::SlotVtableWait) {
            uint64_t liveRef = SafeRd64(slot + R::SlotWaitingThread);
            LRET(tvBool(liveRef > 0x10000));
        }
        uint8_t cancelled = 0, consumed = 0;
        SigReadByte(slot + R::SlotCancelled, cancelled);
        SigReadByte(slot + R::SlotConsumed, consumed);
        LRET(tvBool(cancelled == 0 && consumed == 0));
    }
    if (action == 1) {
        bool ok = SigWriteByte(slot + R::SlotCancelled, 1);
        LRET(tvBool(ok));
    }
    if (action == 2) {
        bool ok = SigWriteByte(slot + R::SlotCancelled, 0);
        LRET(tvBool(ok));
    }
    if (action == 3 || action == 4) {
        if (action == 4) SigWriteByte(slot + R::SlotConsumed, 1);
        SigWriteByte(slot + R::SlotCancelled, 1);
        uint64_t tmp = node;
        typedef void(__fastcall* SignalDisconnect_t)(uint64_t*);
        bool ok = false;
        __try {
            ((SignalDisconnect_t)(g_exe + 0x4FA6930))(&tmp);
            ok = true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            ok = false;
        }
        LRET(tvBool(ok));
    }
    LRET(tvBool(false));
}
