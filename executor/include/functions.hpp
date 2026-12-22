#pragma once
// Named function RVAs for version-43c2aca1168645f1 (rbx-offset-dumper).
#include <Windows.h>
#include <cstdint>

#ifndef REBASE
#define REBASE(Offset) (reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)) + static_cast<uintptr_t>(Offset))
#endif

namespace Functions
{
    namespace Actor
    {
        const uintptr_t desynchronize = REBASE(0x21AB140);
        const uintptr_t synchronize = REBASE(0x21AAC00);
    }
    namespace Callbacks
    {
        const uintptr_t Assign = REBASE(0x1FEE0E0);
    }
    namespace Executor
    {
        const uintptr_t EffectiveCaps = REBASE(0x2009630);
    }
    namespace FFlags
    {
        const uintptr_t GetFFlag = REBASE(0x4FD06A0);
        const uintptr_t SetFFlag = REBASE(0x4FCFBA0);
    }
    namespace Flags
    {
        const uintptr_t FireMouseClick = REBASE(0x4730310);
        const uintptr_t FireMouseHoverEnter = REBASE(0x4731880);
        const uintptr_t FireMouseHoverLeave = REBASE(0x4731A20);
        const uintptr_t FireRightMouseClick = REBASE(0x47304B0);
    }
    namespace Identity
    {
        const uintptr_t GetCapabilities = REBASE(0x1DECA30);
        const uintptr_t GetTlsPointer = REBASE(0x8840);
    }
    namespace Instance
    {
        const uintptr_t CastArgs = REBASE(0x1F67170);
        const uintptr_t GetModuleFromVMStateMap = REBASE(0x21529F0);
        const uintptr_t GetProperty = REBASE(0x1DEADA0);
        const uintptr_t GetValues = REBASE(0x1F64AE0);
        const uintptr_t HashLookup = REBASE(0x34F6570);
        const uintptr_t InternPropertyName = REBASE(0x34F6220);
        const uintptr_t LookupPropertyName = REBASE(0x34F6630);
        const uintptr_t SetParent = REBASE(0x1DF8EC0);
        const uintptr_t WaitForChild = REBASE(0x1543940);
    }
    namespace Instances
    {
        const uintptr_t PushInstance = REBASE(0x1FFD560);
        const uintptr_t PushInstanceObject = REBASE(0x1FFD5F0);
    }
    namespace Luau
    {
        const uintptr_t ClientOnRecieve = REBASE(0x4D234C0);
        const uintptr_t LuaDCallInt = REBASE(0x24C72B0);
        const uintptr_t LuaDThrow = REBASE(0x24C71D0);
        const uintptr_t LuaRef = REBASE(0x24C5B20);
        const uintptr_t LuaResume = REBASE(0x24CCB30);
        const uintptr_t LuaVMLoad = REBASE(0x200D170);
        const uintptr_t LuauExecute = REBASE(0x24F78A0);
        const uintptr_t call_binTM = REBASE(0x25579E0);
        const uintptr_t currfuncname = REBASE(0x1F5A4B0);
        const uintptr_t dumpgco = REBASE(0x2549E90);
        const uintptr_t f_luaopen = REBASE(0x24CD570);
        const uintptr_t freeblock = REBASE(0x254D230);
        const uintptr_t freechunk = REBASE(0x254CBC0);
        const uintptr_t getfunc = REBASE(0x21A6180);
        const uintptr_t index2addr = REBASE(0x24C11A0);
        const uintptr_t luaB_assert = REBASE(0x2516AC0);
        const uintptr_t luaB_error = REBASE(0x2511DD0);
        const uintptr_t luaB_gcinfo = REBASE(0x2514AA0);
        const uintptr_t luaB_getfenv = REBASE(0x25138E0);
        const uintptr_t luaB_getmetatable = REBASE(0x2512D10);
        const uintptr_t luaB_newproxy = REBASE(0x25176C0);
        const uintptr_t luaB_next = REBASE(0x2516020);
        const uintptr_t luaB_print = REBASE(0x2511980);
        const uintptr_t luaB_rawequal = REBASE(0x2513BD0);
        const uintptr_t luaB_rawget = REBASE(0x2513CE0);
        const uintptr_t luaB_rawlen = REBASE(0x2514A00);
        const uintptr_t luaB_rawset = REBASE(0x2514260);
        const uintptr_t luaB_select = REBASE(0x2516B70);
        const uintptr_t luaB_setfenv = REBASE(0x25139A0);
        const uintptr_t luaB_setmetatable = REBASE(0x2512EA0);
        const uintptr_t luaB_tonumber = REBASE(0x2511A40);
        const uintptr_t luaB_tostring = REBASE(0x2517660);
        const uintptr_t luaB_type = REBASE(0x2514AC0);
        const uintptr_t luaB_typeof = REBASE(0x2515570);
        const uintptr_t luaD_growstack = REBASE(0x24C16C0);
        const uintptr_t luaD_preparefinalize = REBASE(0x24C8B90);
        const uintptr_t luaD_rawrunprotected = REBASE(0x24C71A0);
        const uintptr_t luaD_reallocstack = REBASE(0x24C1350);
        const uintptr_t luaD_runfinalizers = REBASE(0x24C8C20);
        const uintptr_t luaD_throw = REBASE(0x24C71D0);
        const uintptr_t luaF_cloneproto = REBASE(0x2551B00);
        const uintptr_t luaF_newproto = REBASE(0x25518B0);
        const uintptr_t luaG_aritherror = REBASE(0x24E2790);
        const uintptr_t luaG_indexerror = REBASE(0x24E28B0);
        const uintptr_t luaG_methoderror = REBASE(0x24E29B0);
        const uintptr_t luaG_missingmembererror = REBASE(0x24E2940);
        const uintptr_t luaG_ordererror = REBASE(0x24E2830);
        const uintptr_t luaG_pusherror = REBASE(0x24E2A20);
        const uintptr_t luaG_readonlyerror = REBASE(0x24E29F0);
        const uintptr_t luaG_runerrorL = REBASE(0x24E34C0);
        const uintptr_t luaG_typeerrorL = REBASE(0x24E26C0);
        const uintptr_t luaH_clone = REBASE(0x254FBD0);
        const uintptr_t luaH_new = REBASE(0x254ED30);
        const uintptr_t luaL_addlstring = REBASE(0x24DA500);
        const uintptr_t luaL_addvalue = REBASE(0x24DA560);
        const uintptr_t luaL_argerrorL = REBASE(0x24CFA20);
        const uintptr_t luaL_error = REBASE(0x24D0A40);
        const uintptr_t luaL_getmetafield = REBASE(0x24D33A0);
        const uintptr_t luaL_prepbuffsize = REBASE(0x24DA160);
        const uintptr_t luaL_requiref = REBASE(0x24D4DF0);
        const uintptr_t luaL_tolstring = REBASE(0x24DBCE0);
        const uintptr_t luaL_typeerrorL = REBASE(0x24CFAA0);
        const uintptr_t luaL_typename = REBASE(0x24D9650);
        const uintptr_t luaM_free = REBASE(0x254CC80);
        const uintptr_t luaM_toobig = REBASE(0x254CB60);
        const uintptr_t luaO_pushfstring = REBASE(0x24C2640);
        const uintptr_t luaR_defaultcreateobject = REBASE(0x2561EC0);
        const uintptr_t luaT_objtypename = REBASE(0x255C690);
        const uintptr_t luaV_doarithimpl_ADD = REBASE(0x255A130);
        const uintptr_t luaV_doarithimpl_DIV = REBASE(0x255A770);
        const uintptr_t luaV_doarithimpl_IDIV = REBASE(0x255A9F0);
        const uintptr_t luaV_doarithimpl_MUL = REBASE(0x255A4F0);
        const uintptr_t luaV_doarithimpl_SUB = REBASE(0x255A310);
        const uintptr_t luaV_doarithimpl_TM_ADD = REBASE(0x255A130);
        const uintptr_t luaV_doarithimpl_TM_DIV = REBASE(0x255A770);
        const uintptr_t luaV_doarithimpl_TM_IDIV = REBASE(0x255A9F0);
        const uintptr_t luaV_doarithimpl_TM_MUL = REBASE(0x255A4F0);
        const uintptr_t luaV_doarithimpl_TM_SUB = REBASE(0x255A310);
        const uintptr_t luaV_doarithimpl_UNM = REBASE(0x255B050);
        const uintptr_t luaV_gettable = REBASE(0x2555DC0);
        const uintptr_t luaV_prepareFORN = REBASE(0x25597D0);
        const uintptr_t luaV_settable = REBASE(0x2556CD0);
        const uintptr_t lua_createtable = REBASE(0x1542EA0);
        const uintptr_t lua_error = REBASE(0x24C53D0);
        const uintptr_t lua_exception = REBASE(0x24C7040);
        const uintptr_t lua_newstate = REBASE(0x24CF560);
        const uintptr_t lua_newuserdata_tagged = REBASE(0x24C53E0);
        const uintptr_t lua_pushfstringL = REBASE(0x24C2640);
        const uintptr_t lua_pushlstring = REBASE(0x24C25D0);
        const uintptr_t lua_resume = REBASE(0x2546DB0);
        const uintptr_t lua_setthreadfinalizer = REBASE(0x24C4D70);
        const uintptr_t lua_settop = REBASE(0x24C1C30);
        const uintptr_t luau_execute = REBASE(0x24F78A0);
        const uintptr_t luau_execute_false = REBASE(0x2504C60);
        const uintptr_t luau_execute_true = REBASE(0x24F8100);
        const uintptr_t newclasspage = REBASE(0x254DCD0);
        const uintptr_t newpage = REBASE(0x254D370);
        const uintptr_t pushfstring_nocheck = REBASE(0x25697F0);
        const uintptr_t raiseerror = REBASE(0x4FB2750);
        const uintptr_t tag_error = REBASE(0x24CFB90);
        namespace bit32
        {
            const uintptr_t arshift = REBASE(0x2548C00);
            const uintptr_t band = REBASE(0x2548620);
            const uintptr_t bnot = REBASE(0x25488D0);
            const uintptr_t bor = REBASE(0x25486D0);
            const uintptr_t btest = REBASE(0x2548650);
            const uintptr_t bxor = REBASE(0x25487D0);
            const uintptr_t byteswap = REBASE(0x25494C0);
            const uintptr_t countlz = REBASE(0x2549220);
            const uintptr_t countrz = REBASE(0x2549370);
            const uintptr_t extract = REBASE(0x2549020);
            const uintptr_t lrotate = REBASE(0x2548E10);
            const uintptr_t lshift = REBASE(0x25489F0);
            const uintptr_t replace = REBASE(0x25490E0);
            const uintptr_t rrotate = REBASE(0x2548E90);
            const uintptr_t rshift = REBASE(0x2548AF0);
        }
        namespace buffer
        {
            const uintptr_t copy = REBASE(0x253D3D0);
            const uintptr_t create = REBASE(0x253B980);
            const uintptr_t fill = REBASE(0x253D6C0);
            const uintptr_t fromstring = REBASE(0x253BA30);
            const uintptr_t len = REBASE(0x253D320);
            const uintptr_t readbits = REBASE(0x253D910);
            const uintptr_t readf64 = REBASE(0x253E850);
            const uintptr_t readi16 = REBASE(0x253E160);
            const uintptr_t readi32 = REBASE(0x253E420);
            const uintptr_t readi8 = REBASE(0x253DEA0);
            const uintptr_t readstring = REBASE(0x253C500);
            const uintptr_t readu16 = REBASE(0x253E2C0);
            const uintptr_t readu32 = REBASE(0x253E580);
            const uintptr_t readu8 = REBASE(0x253E000);
            const uintptr_t tostring = REBASE(0x253BB00);
            const uintptr_t writebits = REBASE(0x253DB50);
            const uintptr_t writef32 = REBASE(0x253EE30);
            const uintptr_t writef64 = REBASE(0x253EFC0);
            const uintptr_t writei16 = REBASE(0x253EB30);
            const uintptr_t writei32 = REBASE(0x253ECB0);
            const uintptr_t writei8 = REBASE(0x253E9B0);
            const uintptr_t writestring = REBASE(0x253D080);
            const uintptr_t writeu16 = REBASE(0x253EB30);
            const uintptr_t writeu32 = REBASE(0x253ECB0);
            const uintptr_t writeu8 = REBASE(0x253E9B0);
        }
        namespace coroutine
        {
            const uintptr_t create = REBASE(0x2542DA0);
            const uintptr_t finally = REBASE(0x2544A70);
            const uintptr_t isyieldable = REBASE(0x2543650);
            const uintptr_t running = REBASE(0x25435E0);
            const uintptr_t status = REBASE(0x2541A40);
            const uintptr_t wrap = REBASE(0x2543310);
            const uintptr_t yield = REBASE(0x2543580);
        }
        namespace debug
        {
            const uintptr_t ConnectionDisconnect = REBASE(0x1FD8100);
            const uintptr_t RobloxLogCrash = REBASE(0x4FAF870);
            const uintptr_t info = REBASE(0x253F670);
            const uintptr_t traceback = REBASE(0x2541850);
        }
        namespace os
        {
            const uintptr_t date = REBASE(0x25224A0);
            const uintptr_t difftime = REBASE(0x2522DB0);
            const uintptr_t time = REBASE(0x2522BA0);
        }
        namespace string
        {
            const uintptr_t byte = REBASE(0x2524F90);
            const uintptr_t find = REBASE(0x25277C0);
            const uintptr_t format = REBASE(0x2529FB0);
            const uintptr_t gmatch = REBASE(0x2527BB0);
            const uintptr_t gsub = REBASE(0x25295E0);
            const uintptr_t len = REBASE(0x2522F60);
            const uintptr_t match = REBASE(0x25277D0);
            const uintptr_t pack = REBASE(0x252DBB0);
            const uintptr_t rep = REBASE(0x2524650);
            const uintptr_t reverse = REBASE(0x2524260);
            const uintptr_t split = REBASE(0x252A540);
            const uintptr_t sub = REBASE(0x2523010);
        }
        namespace utf8
        {
            const uintptr_t codepoint = REBASE(0x251D050);
            const uintptr_t codes = REBASE(0x251E560);
            const uintptr_t len = REBASE(0x64E3690);
            const uintptr_t offset = REBASE(0x251E010);
        }
        namespace vector
        {
            const uintptr_t abs = REBASE(0x25329D0);
            const uintptr_t angle = REBASE(0x2532600);
            const uintptr_t ceil = REBASE(0x2532930);
            const uintptr_t clamp = REBASE(0x2532B00);
            const uintptr_t create = REBASE(0x25320B0);
            const uintptr_t cross = REBASE(0x2532430);
            const uintptr_t dot = REBASE(0x2532500);
            const uintptr_t floor = REBASE(0x2532890);
            const uintptr_t lerp = REBASE(0x2533040);
            const uintptr_t magnitude = REBASE(0x2532260);
            const uintptr_t normalize = REBASE(0x2532350);
            const uintptr_t sign = REBASE(0x2532A40);
        }
    }
    namespace Misc
    {
        const uintptr_t GetLuaStateForInstance = REBASE(0x2018BA0);
        const uintptr_t GetScriptContext = REBASE(0xF60460);
        const uintptr_t Print = REBASE(0x1DA7620);
        const uintptr_t PrintLua = REBASE(0x2511980);
        const uintptr_t Printf = REBASE(0x1DA7620);
    }
    namespace Raknet
    {
        const uintptr_t HandleConnectionState = REBASE(0x4E693D0);
        const uintptr_t ProcessNetworkPacket = REBASE(0x3246590);
        const uintptr_t Receive = REBASE(0x325BFE0);
        const uintptr_t ReceivePop = REBASE(0x3231330);
        const uintptr_t RecvFromLoop = REBASE(0x3247150);
        const uintptr_t Send = REBASE(0x323A0B0);
        const uintptr_t SendRaw = REBASE(0x3230BB0);
        const uintptr_t SendShared = REBASE(0x32310F0);
        const uintptr_t SendStream = REBASE(0x3230E80);
        const uintptr_t SerializePing = REBASE(0x4E326F0);
        const uintptr_t convertItemEnumToString = REBASE(0x4DB0CD0);
        namespace RakPeer
        {
            const uintptr_t OnOpenConnectionReply1 = REBASE(0x3249270);
            const uintptr_t Receive = REBASE(0x3231330);
            const uintptr_t SendPacketsToSelf = REBASE(0x322F810);
            const uintptr_t setServerMachineAddress = REBASE(0x324F360);
        }
    }
    namespace RbxTransport
    {
        const uintptr_t Encrypt = REBASE(0x271A120);
        namespace App
        {
            const uintptr_t Destructor = REBASE(0x264FB30);
            const uintptr_t Receive = REBASE(0x264A420);
            const uintptr_t ReceiveMaxBytes = REBASE(0x264AD60);
            const uintptr_t Send = REBASE(0x264A0B0);
        }
        namespace Client
        {
            const uintptr_t ChannelConfig = REBASE(0x45EB270);
            const uintptr_t Destructor = REBASE(0x45EB470);
            const uintptr_t Send = REBASE(0x45EB590);
            const uintptr_t SendStream = REBASE(0x45EB870);
        }
        namespace Stream
        {
            const uintptr_t Append = REBASE(0x265F2B0);
            const uintptr_t Create = REBASE(0x58ECA00);
            const uintptr_t Destroy = REBASE(0x26117A0);
        }
    }
    namespace Reflection
    {
        const uintptr_t GetProperty = REBASE(0x1DEADA0);
        const uintptr_t GetPropertyData = REBASE(0x1DEDF40);
    }
    namespace Requested
    {
        const uintptr_t CreateThreadRef = REBASE(0x1FCE210);
        const uintptr_t DestroyThreadRef = REBASE(0x1FCE710);
        const uintptr_t GetVm = REBASE(0x2018BA0);
        const uintptr_t LockSignal = REBASE(0x394CDC0);
        const uintptr_t LockThreadRef = REBASE(0xB44EA0);
        const uintptr_t PushVariant = REBASE(0x1F6EA90);
        const uintptr_t QueueParallel = REBASE(0x20F0E40);
        const uintptr_t ReadVariant = REBASE(0x1F67170);
        const uintptr_t SignalDisconnect = REBASE(0x4FA6930);
        const uintptr_t UnlockSignal = REBASE(0x394CE30);
    }
    namespace RobloxThread
    {
        const uintptr_t GetCapabilities = REBASE(0x1DECA30);
        const uintptr_t GetLuaStateForInstance = REBASE(0x2018BA0);
        const uintptr_t GetTssSlot = REBASE(0x8840);
    }
    namespace ScriptContext
    {
        const uintptr_t Resume = REBASE(0x20EA070);
        const uintptr_t ResumeParallelWaitingScripts = REBASE(0x20F24F0);
        const uintptr_t TaskQueue = REBASE(0x2179880);
        const uintptr_t whjs_step = REBASE(0x20E0FA0);
    }
    namespace Scripts
    {
        const uintptr_t GetHash = REBASE(0x201FDE0);
    }
    namespace Signals
    {
        const uintptr_t BodyInit = REBASE(0x4FA8030);
        const uintptr_t Connect = REBASE(0x4FA7120);
        const uintptr_t ConnectionRelease = REBASE(0x4FA6E80);
        const uintptr_t DisconnectConnect = REBASE(0x1FD8100);
        const uintptr_t FireTouchInterest = REBASE(0x155F470);
        const uintptr_t InvokeClient = REBASE(0x405A600);
        const uintptr_t InvokeServer = REBASE(0x405E3C0);
        const uintptr_t IsLegalSendEvent = REBASE(0x4EDF150);
        const uintptr_t IterBegin = REBASE(0x4FA74F0);
        const uintptr_t IterEnd = REBASE(0x4FA7570);
        const uintptr_t TouchInterest = REBASE(0xB5F260);
    }
    namespace Task
    {
        const uintptr_t cancel = REBASE(0x21ACDE0);
        const uintptr_t defer = REBASE(0x21ABE60);
        const uintptr_t spawn = REBASE(0x21AC340);
        const uintptr_t wait = REBASE(0x21ACB50);
    }
    namespace Vtbl
    {
        const uintptr_t LuaAsyncSlot0 = REBASE(0x20045D0);
        const uintptr_t LuaSyncSlot0 = REBASE(0x2004750);
    }
} // namespace Functions
