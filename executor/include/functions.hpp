#pragma once
// Named function RVAs for version-c1f9d027352b4852 (rbx-offset-dumper).
#include <Windows.h>
#include <cstdint>

#ifndef REBASE
#define REBASE(Offset) (reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)) + static_cast<uintptr_t>(Offset))
#endif

namespace Functions
{
    namespace Actor
    {
        const uintptr_t desynchronize = REBASE(0x21AB180);
        const uintptr_t synchronize = REBASE(0x21AAC40);
    }
    namespace Executor
    {
        const uintptr_t EffectiveCaps = REBASE(0x2009670);
    }
    namespace FFlags
    {
        const uintptr_t GetFFlag = REBASE(0x4FD0C90);
        const uintptr_t SetFFlag = REBASE(0x4FD0190);
    }
    namespace Flags
    {
        const uintptr_t FireMouseClick = REBASE(0x47306E0);
        const uintptr_t FireMouseHoverEnter = REBASE(0x4731C50);
        const uintptr_t FireMouseHoverLeave = REBASE(0x4731DF0);
        const uintptr_t FireRightMouseClick = REBASE(0x4730880);
    }
    namespace Identity
    {
        const uintptr_t GetCapabilities = REBASE(0x1DECA70);
        const uintptr_t GetTlsPointer = REBASE(0x8840);
    }
    namespace Instance
    {
        const uintptr_t CastArgs = REBASE(0x1F671B0);
    }
    namespace Luau
    {
        const uintptr_t LuaDCallInt = REBASE(0x24C72F0);
        const uintptr_t LuaResume = REBASE(0x24CCB70);
        const uintptr_t LuaVMLoad = REBASE(0x200D1B0);
        const uintptr_t LuauExecute = REBASE(0x24F78E0);
        const uintptr_t luaB_assert = REBASE(0x2516B00);
        const uintptr_t luaB_error = REBASE(0x2511E10);
        const uintptr_t luaB_gcinfo = REBASE(0x2514AE0);
        const uintptr_t luaB_getfenv = REBASE(0x2513920);
        const uintptr_t luaB_getmetatable = REBASE(0x2512D50);
        const uintptr_t luaB_newproxy = REBASE(0x2517700);
        const uintptr_t luaB_next = REBASE(0x2516060);
        const uintptr_t luaB_print = REBASE(0x25119C0);
        const uintptr_t luaB_rawequal = REBASE(0x2513C10);
        const uintptr_t luaB_rawget = REBASE(0x2513D20);
        const uintptr_t luaB_rawlen = REBASE(0x2514A40);
        const uintptr_t luaB_rawset = REBASE(0x25142A0);
        const uintptr_t luaB_select = REBASE(0x2516BB0);
        const uintptr_t luaB_setfenv = REBASE(0x25139E0);
        const uintptr_t luaB_setmetatable = REBASE(0x2512EE0);
        const uintptr_t luaB_tonumber = REBASE(0x2511A80);
        const uintptr_t luaB_tostring = REBASE(0x25176A0);
        const uintptr_t luaB_type = REBASE(0x2514B00);
        const uintptr_t luaB_typeof = REBASE(0x25155B0);
        const uintptr_t luaD_growstack = REBASE(0x24C1700);
        const uintptr_t luaD_rawrunprotected = REBASE(0x24C71E0);
        const uintptr_t luaD_throw = REBASE(0x24C7210);
        const uintptr_t luaF_cloneproto = REBASE(0x2551B40);
        const uintptr_t luaH_new = REBASE(0x254ED70);
        const uintptr_t luaL_error = REBASE(0x24D0A80);
        const uintptr_t luaL_where = REBASE(0x24CFC00);
        const uintptr_t lua_error = REBASE(0x24C5410);
        const uintptr_t lua_newuserdata_tagged = REBASE(0x24C5420);
        const uintptr_t lua_pushlstring = REBASE(0x24C2610);
        const uintptr_t lua_settop = REBASE(0x24C1C70);
        const uintptr_t luau_execute = REBASE(0x24F78E0);
        const uintptr_t luau_execute_false = REBASE(0x2504CA0);
        const uintptr_t luau_execute_true = REBASE(0x24F8140);
        namespace bit32
        {
            const uintptr_t arshift = REBASE(0x2548C40);
            const uintptr_t band = REBASE(0x2548660);
            const uintptr_t bnot = REBASE(0x2548910);
            const uintptr_t bor = REBASE(0x2548710);
            const uintptr_t btest = REBASE(0x2548690);
            const uintptr_t bxor = REBASE(0x2548810);
            const uintptr_t byteswap = REBASE(0x2549500);
            const uintptr_t countlz = REBASE(0x2549260);
            const uintptr_t countrz = REBASE(0x25493B0);
            const uintptr_t extract = REBASE(0x2549060);
            const uintptr_t lrotate = REBASE(0x2548E50);
            const uintptr_t lshift = REBASE(0x2548A30);
            const uintptr_t replace = REBASE(0x2549120);
            const uintptr_t rrotate = REBASE(0x2548ED0);
            const uintptr_t rshift = REBASE(0x2548B30);
        }
        namespace buffer
        {
            const uintptr_t copy = REBASE(0x253D410);
            const uintptr_t create = REBASE(0x253B9C0);
            const uintptr_t fill = REBASE(0x253D700);
            const uintptr_t fromstring = REBASE(0x253BA70);
            const uintptr_t len = REBASE(0x253D360);
            const uintptr_t readbits = REBASE(0x253D950);
            const uintptr_t readf32 = REBASE(0x253E720);
            const uintptr_t readf64 = REBASE(0x253E890);
            const uintptr_t readi16 = REBASE(0x253E1A0);
            const uintptr_t readi32 = REBASE(0x253E460);
            const uintptr_t readi8 = REBASE(0x253DEE0);
            const uintptr_t readstring = REBASE(0x253C540);
            const uintptr_t readu16 = REBASE(0x253E300);
            const uintptr_t readu32 = REBASE(0x253E5C0);
            const uintptr_t readu8 = REBASE(0x253E040);
            const uintptr_t tostring = REBASE(0x253BB40);
            const uintptr_t writebits = REBASE(0x253DB90);
            const uintptr_t writef32 = REBASE(0x253EE70);
            const uintptr_t writef64 = REBASE(0x253F000);
            const uintptr_t writei16 = REBASE(0x253EB70);
            const uintptr_t writei32 = REBASE(0x253ECF0);
            const uintptr_t writei8 = REBASE(0x253E9F0);
            const uintptr_t writestring = REBASE(0x253D0C0);
            const uintptr_t writeu16 = REBASE(0x253EB70);
            const uintptr_t writeu32 = REBASE(0x253ECF0);
            const uintptr_t writeu8 = REBASE(0x253E9F0);
        }
        namespace coroutine
        {
            const uintptr_t create = REBASE(0x2542DE0);
            const uintptr_t finally = REBASE(0x2544AB0);
            const uintptr_t isyieldable = REBASE(0x2543690);
            const uintptr_t running = REBASE(0x2543620);
            const uintptr_t status = REBASE(0x2541A80);
            const uintptr_t wrap = REBASE(0x2543350);
            const uintptr_t yield = REBASE(0x25435C0);
        }
        namespace debug
        {
            const uintptr_t info = REBASE(0x253F6B0);
            const uintptr_t traceback = REBASE(0x2541890);
        }
        namespace math
        {
            const uintptr_t abs = REBASE(0x2534F40);
            const uintptr_t acos = REBASE(0x25356B0);
            const uintptr_t asin = REBASE(0x25355C0);
            const uintptr_t atan = REBASE(0x25357A0);
            const uintptr_t atan2 = REBASE(0x2535890);
            const uintptr_t ceil = REBASE(0x25359F0);
            const uintptr_t clamp = REBASE(0x25376B0);
            const uintptr_t cos = REBASE(0x2535200);
            const uintptr_t cosh = REBASE(0x25352F0);
            const uintptr_t deg = REBASE(0x2536460);
            const uintptr_t exp = REBASE(0x2536370);
            const uintptr_t floor = REBASE(0x2535AE0);
            const uintptr_t fmod = REBASE(0x2535BD0);
            const uintptr_t frexp = REBASE(0x2536640);
            const uintptr_t isfinite = REBASE(0x2538160);
            const uintptr_t isinf = REBASE(0x2538070);
            const uintptr_t isnan = REBASE(0x2537F90);
            const uintptr_t ldexp = REBASE(0x2536740);
            const uintptr_t lerp = REBASE(0x2537DB0);
            const uintptr_t log = REBASE(0x25360C0);
            const uintptr_t log10 = REBASE(0x2536280);
            const uintptr_t map = REBASE(0x2537AD0);
            const uintptr_t max = REBASE(0x2536A10);
            const uintptr_t min = REBASE(0x25368B0);
            const uintptr_t modf = REBASE(0x2535D30);
            const uintptr_t noise = REBASE(0x2537370);
            const uintptr_t pow = REBASE(0x2535F60);
            const uintptr_t rad = REBASE(0x2536550);
            const uintptr_t random = REBASE(0x2536B70);
            const uintptr_t randomseed = REBASE(0x2536E90);
            const uintptr_t round = REBASE(0x25379E0);
            const uintptr_t sign = REBASE(0x25378E0);
            const uintptr_t sin = REBASE(0x2535020);
            const uintptr_t sinh = REBASE(0x2535110);
            const uintptr_t sqrt = REBASE(0x2535E60);
            const uintptr_t tan = REBASE(0x25353E0);
            const uintptr_t tanh = REBASE(0x25354D0);
        }
        namespace os
        {
            const uintptr_t clock = REBASE(0x251FE40);
            const uintptr_t date = REBASE(0x25224E0);
            const uintptr_t difftime = REBASE(0x2522DF0);
            const uintptr_t time = REBASE(0x2522BE0);
        }
        namespace string
        {
            const uintptr_t byte = REBASE(0x2524FD0);
            const uintptr_t char = REBASE(0x2525260);
            const uintptr_t find = REBASE(0x2527800);
            const uintptr_t format = REBASE(0x2529FF0);
            const uintptr_t gmatch = REBASE(0x2527BF0);
            const uintptr_t gsub = REBASE(0x2529620);
            const uintptr_t len = REBASE(0x2522FA0);
            const uintptr_t lower = REBASE(0x25243F0);
            const uintptr_t match = REBASE(0x2527810);
            const uintptr_t pack = REBASE(0x252DBF0);
            const uintptr_t packsize = REBASE(0x252E550);
            const uintptr_t rep = REBASE(0x2524690);
            const uintptr_t reverse = REBASE(0x25242A0);
            const uintptr_t split = REBASE(0x252A580);
            const uintptr_t sub = REBASE(0x2523050);
            const uintptr_t unpack = REBASE(0x252E8C0);
            const uintptr_t upper = REBASE(0x2524540);
        }
        namespace table
        {
            const uintptr_t clear = REBASE(0x24F57E0);
            const uintptr_t clone = REBASE(0x24F5A30);
            const uintptr_t concat = REBASE(0x24F2080);
            const uintptr_t create = REBASE(0x24F47E0);
            const uintptr_t find = REBASE(0x24F4FC0);
            const uintptr_t foreach = REBASE(0x24EE910);
            const uintptr_t foreachi = REBASE(0x24EDB90);
            const uintptr_t freeze = REBASE(0x24F5830);
            const uintptr_t getn = REBASE(0x24EFD40);
            const uintptr_t insert = REBASE(0x24F0F20);
            const uintptr_t isfrozen = REBASE(0x24F5980);
            const uintptr_t maxn = REBASE(0x24EFA80);
            const uintptr_t move = REBASE(0x24F1490);
            const uintptr_t pack = REBASE(0x24F23A0);
            const uintptr_t remove = REBASE(0x24F1120);
            const uintptr_t sort = REBASE(0x24F4660);
            const uintptr_t unpack = REBASE(0x24F2FE0);
        }
        namespace utf8
        {
            const uintptr_t char = REBASE(0x251D430);
            const uintptr_t codepoint = REBASE(0x251D090);
            const uintptr_t codes = REBASE(0x251E5A0);
            const uintptr_t len = REBASE(0x251CDB0);
            const uintptr_t offset = REBASE(0x251E050);
        }
        namespace vector
        {
            const uintptr_t abs = REBASE(0x2532A10);
            const uintptr_t angle = REBASE(0x2532640);
            const uintptr_t ceil = REBASE(0x2532970);
            const uintptr_t clamp = REBASE(0x2532B40);
            const uintptr_t create = REBASE(0x25320F0);
            const uintptr_t cross = REBASE(0x2532470);
            const uintptr_t dot = REBASE(0x2532540);
            const uintptr_t floor = REBASE(0x25328D0);
            const uintptr_t lerp = REBASE(0x2533080);
            const uintptr_t magnitude = REBASE(0x25322A0);
            const uintptr_t max = REBASE(0x2532DD0);
            const uintptr_t min = REBASE(0x2532CB0);
            const uintptr_t normalize = REBASE(0x2532390);
            const uintptr_t sign = REBASE(0x2532A80);
        }
    }
    namespace Misc
    {
        const uintptr_t Print = REBASE(0x1DA7660);
        const uintptr_t PrintLua = REBASE(0x25119C0);
        const uintptr_t Printf = REBASE(0x1DA7660);
    }
    namespace Raknet
    {
        const uintptr_t ProcessNetworkPacket = REBASE(0x3246960);
        const uintptr_t Receive = REBASE(0x325C3B0);
        const uintptr_t ReceivePop = REBASE(0x3231700);
        const uintptr_t RecvFromLoop = REBASE(0x3247520);
        const uintptr_t SendRaw = REBASE(0x3230F80);
        const uintptr_t SendShared = REBASE(0x32314C0);
        const uintptr_t SendStream = REBASE(0x3231250);
        const uintptr_t SerializePing = REBASE(0x4E32CE0);
    }
    namespace RbxTransport
    {
        namespace App
        {
            const uintptr_t Send = REBASE(0x264A130);
        }
        namespace Client
        {
            const uintptr_t Send = REBASE(0x45EB960);
            const uintptr_t SendStream = REBASE(0x45EBC40);
        }
        namespace Stream
        {
            const uintptr_t Append = REBASE(0x265F330);
            const uintptr_t Create = REBASE(0x58ECFF0);
            const uintptr_t Destroy = REBASE(0x26117E0);
        }
    }
    namespace Requested
    {
        const uintptr_t CreateThreadRef = REBASE(0x1FCE250);
        const uintptr_t DestroyThreadRef = REBASE(0x1FCE750);
        const uintptr_t LockThreadRef = REBASE(0xB44EE0);
        const uintptr_t QueueParallel = REBASE(0x20F0E80);
    }
    namespace RobloxThread
    {
        const uintptr_t GetCapabilities = REBASE(0x1DECA70);
        const uintptr_t GetTssSlot = REBASE(0x8840);
    }
    namespace Signals
    {
        const uintptr_t Connect = REBASE(0x4FA7710);
        const uintptr_t ConnectionRelease = REBASE(0x4FA7470);
        const uintptr_t FireTouchInterest = REBASE(0x155F4B0);
        const uintptr_t IterBegin = REBASE(0x4FA7AE0);
        const uintptr_t IterEnd = REBASE(0x4FA7B60);
    }
    namespace Vtbl
    {
        const uintptr_t LuaAsyncSlot0 = REBASE(0x2004610);
        const uintptr_t LuaSyncSlot0 = REBASE(0x2004790);
    }
} // namespace Functions
