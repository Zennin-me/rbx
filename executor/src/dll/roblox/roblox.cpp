#include "roblox.hpp"
#include "../vm/call_helpers.hpp"
#include <cstring>

uint64_t g_gameInstance = 0;
uint64_t g_instanceMetatable = 0;
uint8_t g_instanceTag = 0;

namespace RBXVM
{
    static bool PlausibleTable(uint64_t p) {
        if (p < 0x10000 || p > 0x7FFFFFFFFFFFULL) return false;
        __try {
            uint8_t tt = rd8(p);
            return tt == TT_TABLE;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    static uint64_t DecodeMetaCandidate(uint64_t udata) {
        uint64_t raw = rd64(udata + Udata::Metatable);
        uint64_t field = udata + Udata::Metatable;
        uint64_t candidates[4] = {
            raw - field, // VM1
            field - raw, // VM2
            raw ^ field, // VM3
            raw + field, // VM4
        };
        for (uint64_t c : candidates) if (PlausibleTable(c)) return c;
        return 0;
    }

    void InitRobloxBridge() {
        TValue game{};
        if (!TryGetGame(game)) return;
        if (game.tt != TT_USERDATA || game.val < 0x10000) return;
        uint64_t u = game.val;
        uint32_t len = rd32(u + Udata::Len);
        uint8_t tag = rd8(u + Udata::Tag);
        uint64_t udataMeta = DecodeMetaCandidate(u);
        uint64_t inst = len >= 8 ? rd64(u + Udata::Data) : 0;
        g_instanceMetatable = udataMeta;
        g_instanceTag = tag;
        g_gameInstance = inst;
    }

    bool TryGetGame(TValue& out) {
        std::vector<TValue> r;
        if (!CallHelper("get_game", {}, r) || r.empty()) return false;
        out = r[0];
        return out.tt == TT_USERDATA && out.val > 0x10000;
    }

    uint64_t GetGameInstance() { return g_gameInstance; }

    bool TryGetInstance(const TValue& tv, uint64_t& outInstance, uint64_t* outUdata) {
        if (tv.tt != TT_USERDATA || tv.val < 0x10000) return false;
        uint64_t u = tv.val;
        uint32_t len;
        uint8_t tag;
        __try {
            len = rd32(u + Udata::Len);
            tag = rd8(u + Udata::Tag);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
        if (len < 8 || len > 64) return false;
        if (g_instanceMetatable) {
            if (g_instanceTag && tag != g_instanceTag) return false;
            uint64_t meta = DecodeMetaCandidate(u);
            if (g_instanceMetatable != meta) return false;
        } else if (len != 16) {
            return false;
        }
        uint64_t inst = rd64(u + Udata::Data);
        if (inst < 0x10000) return false;
        outInstance = inst;
        if (outUdata) *outUdata = u;
        return true;
    }

    bool GetMetatablePtr(const TValue& tv, uint64_t& outMetatable) {
        outMetatable = 0;
        if (tv.tt == TT_TABLE && tv.val > 0x10000) {
            uint64_t mt = rd64(tv.val + Table::Metatable);
            if (mt > 0x10000) { outMetatable = mt; return true; }
            return false;
        }
        if (tv.tt == TT_USERDATA && tv.val > 0x10000) {
            uint64_t inst = 0;
            if (TryGetInstance(tv, inst)) {
                if (g_instanceMetatable) { outMetatable = g_instanceMetatable; return true; }
            }
            uint64_t mt = DecodeMetaCandidate(tv.val);
            if (mt) { outMetatable = mt; return true; }
        }
        return false;
    }

    bool PushInstanceFromSharedPtr(const void* sharedPtr) {
        // version-c1f9d027352b4852 (0.751.0.7511602): PushInstance shifted
        // from the 43c2 profile's 0x1FFD560 to 0x1FFD5A0.
        typedef void (__fastcall *PushInstance_t)(void* L, const void* sp);
        auto fn = (PushInstance_t)(g_exe + 0x1FFD5A0);
        uint64_t L = CurL();
        uint64_t before = rd64(L + R::L_Top);
        __try {
            fn((void*)L, sharedPtr);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
        uint64_t after = rd64(L + R::L_Top);
        return after >= before + 16;
    }

    bool PushInstanceFromUdata(uint64_t udata) {
        if (udata < 0x10000) return false;
        return PushInstanceFromSharedPtr((const void*)(udata + Udata::Data));
    }

    static bool SafeReadWeakPtrPair(uint64_t addr, uint64_t& ptr, uint64_t& ctrl) {
        ptr = ctrl = 0;
        __try {
            ptr = rd64(addr);
            ctrl = rd64(addr + 8);
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    bool PushInstanceFromWeakPtr(uint64_t weakPtrAddr) {
        if (weakPtrAddr < 0x10000) return false;
        uint64_t ptr = 0, ctrl = 0;
        if (!SafeReadWeakPtrPair(weakPtrAddr, ptr, ctrl)) return false;
        if (ptr < 0x10000 || ctrl < 0x10000) return false;
        try {
            auto* wp = reinterpret_cast<const std::weak_ptr<void>*>(weakPtrAddr);
            std::shared_ptr<void> sp = wp->lock();
            if (!sp) return false;
            return PushInstanceFromSharedPtr(&sp);
        } catch (...) {
            return false;
        }
    }

    ProtoClosure GetClosureInfo(const TValue& tv) {
        ProtoClosure out{};
        if (tv.tt != TT_FUNCTION || tv.val < 0x10000) return out;
        uint64_t cl = tv.val;
        out.closure = cl;
        out.isC = ClosureIsC(cl);
        if (!out.isC) out.proto = ClosureProto(cl);
        return out;
    }

    TValue ReadUpvalueSlot(uint64_t cl, int index1, bool* outOk) {
        if (outOk) *outOk = false;
        if (cl < 0x10000 || index1 < 1) return tvNil();
        uint8_t nup = ClosureNupvalues(cl);
        if (index1 > nup) return tvNil();
        uint64_t slotAddr = cl + Closure::LuaUpRefs + (uint64_t)(index1 - 1) * 16;
        TValue slot = *(TValue*)slotAddr;
        TValue result = slot;
        if (slot.tt == TT_UPVAL) {
            if (slot.val < 0x10000) return tvNil();
            uint64_t vp = rd64(slot.val + UpVal::ValuePtr);
            if (vp < 0x10000) return tvNil();
            result = *(TValue*)vp;
        }
        if (outOk) *outOk = true;
        return result;
    }

    bool WriteUpvalueSlot(uint64_t cl, int index1, const TValue& value) {
        if (cl < 0x10000 || index1 < 1) return false;
        uint8_t nup = ClosureNupvalues(cl);
        if (index1 > nup) return false;
        uint64_t slotAddr = cl + Closure::LuaUpRefs + (uint64_t)(index1 - 1) * 16;
        TValue slot = *(TValue*)slotAddr;
        uint64_t dst = slotAddr;
        if (slot.tt == TT_UPVAL) {
            if (slot.val < 0x10000) return false;
            dst = rd64(slot.val + UpVal::ValuePtr);
            if (dst < 0x10000) return false;
        }
        *(TValue*)dst = value;
        return true;
    }
} // namespace RBXVM
