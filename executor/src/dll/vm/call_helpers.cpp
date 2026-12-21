#include "call_helpers.hpp"
#include <Windows.h>
#include <cstring>

std::unordered_map<std::string, uint64_t> g_helpers;
std::recursive_mutex g_helpersMutex;

uint64_t FindHelper(const std::string& name) {
    std::lock_guard<std::recursive_mutex> lk(g_helpersMutex);
    auto it = g_helpers.find(name);
    return it == g_helpers.end() ? 0 : it->second;
}

namespace {
struct CallCtx {
    uint64_t funcSlot;
};

int __cdecl CallBody(void* L, void* ud) {
    CallCtx* c = (CallCtx*)ud;
    typedef void (__fastcall *LuaDCallInt_t)(void*, void*, int, int);
    ((LuaDCallInt_t)(g_exe + R::LuaDCallInt))((void*)L, (void*)c->funcSlot, -1, 0);
    return 0;
}
} // namespace

bool CallClosure(uint64_t closure, const std::vector<TValue>& args, int nresultsWanted,
                 std::vector<TValue>& results, int* outStatus, bool propagateError) {
    results.clear();
    if (outStatus) *outStatus = 0;
    uint64_t L = CurL();
    if (L < 0x10000 || closure < 0x10000) return false;
    if (!EnsureLuaStack(L, (int)args.size() + 8)) return false;
    uint64_t stack0 = rd64(L + R::L_Stack);
    uint64_t top = LTop();
    uint64_t base = LBase();
    uint64_t ci = LCi();
    uint64_t baseCi = rd64(L + R::L_BaseCi);
    if (top < stack0 || base < stack0 || ci < baseCi) return false;
    size_t topOff = (size_t)(top - stack0);
    size_t baseOff = (size_t)(base - stack0);
    size_t ciIdx = (size_t)((ci - baseCi) / R::Ci_Size);
    uint16_t nCcalls = *(uint16_t*)(L + R::L_NCCalls);
    uint16_t baseCcalls = *(uint16_t*)(L + R::L_BaseCCalls);
    uint8_t status = rd8(L + R::L_Status);

    *(TValue*)top = tvObj(closure, TT_FUNCTION);
    for (size_t i = 0; i < args.size(); ++i) *(TValue*)(top + 16 + i * 16) = args[i];
    wr64(L + R::L_Top, top + 16 + args.size() * 16);

    CallCtx ctx{ top };
    typedef int (__cdecl *RawRunProtected_t)(void*, int (__cdecl*)(void*, void*), void*);
    int rs = ((RawRunProtected_t)(g_exe + R::LuaDRawRunProtected))((void*)L, &CallBody, &ctx);

    // luaD_callint may reallocate the Lua stack; recompute pointers from the fresh stack.
    uint64_t newStack = rd64(L + R::L_Stack);
    uint64_t ntop = newStack + topOff;
    uint64_t newTop = LTop();
    int n = newTop >= ntop ? (int)((newTop - ntop) / 16) : 0;
    TValue errorObj{};
    if (rs != 0 && n > 0) errorObj = *(TValue*)(newTop - 16);
    if (rs == 0) {
        for (int i = 0; i < n && i < 16; ++i) results.push_back(*(TValue*)(ntop + i * 16));
    }
    // Restore caller frame even if the helper raised a Lua error.
    uint64_t newBaseCi = rd64(L + R::L_BaseCi);
    wr64(L + R::L_Ci, newBaseCi + (uint64_t)ciIdx * R::Ci_Size);
    wr64(L + R::L_Base, newStack + baseOff);
    wr64(L + R::L_Top, ntop);
    *(uint16_t*)(L + R::L_NCCalls) = nCcalls;
    *(uint16_t*)(L + R::L_BaseCCalls) = baseCcalls;
    wr8(L + R::L_Status, status);
    if (outStatus) *outStatus = rs;
    if (rs != 0 && propagateError) {
        *(TValue*)ntop = errorObj;
        wr64(L + R::L_Top, ntop + 16);
        typedef int (__fastcall *LuaError_t)(void*);
        ((LuaError_t)(g_exe + R::LuaError))((void*)L);
    }
    return rs == 0;
}

bool CallHelper(const std::string& name, const std::vector<TValue>& args, std::vector<TValue>& results) {
    uint64_t fn = FindHelper(name);
    if (!fn) return false;
    return CallClosure(fn, args, -1, results);
}
