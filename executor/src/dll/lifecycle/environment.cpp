#include "environment.hpp"
#include "../vm/registry.hpp"
#include "../vm/api.hpp"
#include "../vm/call_helpers.hpp"
#include "../vm/closures.hpp"
#include "../logging/logging.hpp"
#include "../vm/lua.hpp"
#include "../roblox/roblox.hpp"
#include "state.hpp"
#include <string>
#include <utility>
#include <vector>

namespace {

const char* kListBuildHelper =
    "local args = table.pack(...)\n"
    "local n = args[1]\n"
    "local t = table.create(n)\n"
    "for i = 1, n do t[i] = args[i + 1] end\n"
    "return t\n";

const char* kListAppendHelper =
    "local args = table.pack(...)\n"
    "local t = args[1]\n"
    "local n = args[2]\n"
    "local len = #t\n"
    "for i = 1, n do t[len + i] = args[i + 2] end\n"
    "return t\n";

const char* kResponseBuildHelper =
    "local args = table.pack(...)\n"
    "local ok, code, body, rawHeaders, msg = args[1], args[2], args[3], args[4], args[5]\n"
    "local headers = {}\n"
    "for line in string.gmatch(rawHeaders or '', '[^\\r\\n]+') do\n"
    "  local k, v = string.match(line, '^([^:]+):%s*(.*)$')\n"
    "  if k then headers[string.lower(k)] = v; headers[k] = v end\n"
    "end\n"
    "return { Success = ok, StatusCode = code, StatusMessage = msg, Body = body, Headers = headers }\n";

const char* kRegisterHelper =
    "local env = ...\n"
    "local args = table.pack(select(2, ...))\n"
    "local mt = getmetatable(env)\n"
    "local gt = mt and mt.__index\n"
    "for i = 1, args.n, 2 do\n"
    "  local name, fn = args[i], args[i + 1]\n"
    "  local parts = string.split(name, '.')\n"
    "  local t = env\n"
    "  for j = 1, #parts - 1 do\n"
    "    local nxt = rawget(t, parts[j])\n"
    "    if nxt == nil and j == 1 and gt then\n"
    "      local inherited = gt[parts[j]]\n"
    "      if type(inherited) == 'table' then\n"
    "        nxt = {}\n"
    "        for k, v in pairs(inherited) do nxt[k] = v end\n"
    "        rawset(t, parts[j], nxt)\n"
    "      end\n"
    "    end\n"
    "    if type(nxt) ~= 'table' then nxt = {}; rawset(t, parts[j], nxt) end\n"
    "    t = nxt\n"
    "  end\n"
    "  rawset(t, parts[#parts], fn)\n"
    "end\n";

const char* kStoreRoot =
    "local a = table.pack(...); rawset(a[1], '__bewst_me_root', a[2]); return true";

static const char* kBootstrapChunk1 = R"NSLUA(
local realGame = game
local nativeTaskSpawn = task.spawn
local nativeTaskDefer = task.defer
local nativeTaskWait = task.wait
local function nsHttpGet(self, url, ...)
    local target = type(self) == "string" and url == nil and self or url
    local id = __ns_http_async("GET", tostring(target), "")
    if not id or id == 0 then error("http request failed", 2) end
    while true do
        nativeTaskWait()
        local done, status, body, err = __ns_http_poll(id)
        if done then
            if body ~= nil and status and status >= 200 and status < 300 then return body end
            error(err or "http request failed", 2)
        end
    end
end
ns_http_get = nsHttpGet
local nsHttpPost = ns_http_post
local nativeHookMetamethod = hookmetamethod
local nativeGetNamecallMethod = getnamecallmethod
local nativeCheckCaller = checkcaller
local nativeSetNamecallMethod = __ns_set_namecall_method
local nativeSetGameIndexHook = __ns_set_game_index_hook
local nativeArmIndexBypass = __ns_arm_index_bypass
local realMt = getrawmetatable and getrawmetatable(realGame) or nil
local origInstanceNamecall = realMt and rawget(realMt, "__namecall") or nil
local origInstanceIndex = realMt and rawget(realMt, "__index") or nil
local nsRuntime = { created = setmetatable({}, { __mode = "v" }), createdN = 0,
    specialNames = setmetatable({}, { __mode = "k" }),
    signalStates = setmetatable({}, { __mode = "k" }),
    renderSteps = {}, runServiceProxy = nil, avatarEditorProxy = nil, renvProxy = nil,
    namecallHook = nil, indexHook = nil }
-- Hook context is tracked per Lua thread: a hook invoked on a foreign thread
-- can error without unwinding through our wrapper, and that must never leak
-- checkcaller/getnamecallmethod state into the executor thread.
local hookThreadStates = setmetatable({}, { __mode = "k" })
local function hookThreadState()
    local co = coroutine.running()
    local st = hookThreadStates[co]
    if st == nil then
        st = { currentMethod = nil, hookDepth = 0 }
        hookThreadStates[co] = st
    end
    return st
end

cache = cache or {}
cache.invalidate = ns_cache_invalidate
cache.iscached = ns_cache_iscached
cache.replace = ns_cache_replace

-- MemStorageService is RobloxScript-gated. Emulate its key/value store for
-- executor scripts without exposing the broad RobloxScript capability.
do
    local memStore = {}
    local function keyStr(k) return tostring(k) end
    -- Instance methods are unbound when indexed; self is the first argument.
    local function memSetItem(self, k, v)
        memStore[keyStr(k)] = tostring(v)
    end
    local function memGetItem(self, k, defaultValue)
        local v = memStore[keyStr(k)]
        if v == nil then return defaultValue end
        return v
    end
    local function memHasItem(self, k)
        return memStore[keyStr(k)] ~= nil
    end
    local function memRemoveItem(self, k)
        memStore[keyStr(k)] = nil
    end
    __ns_set_helper("mem_set_item", memSetItem)
    __ns_set_helper("mem_get_item", memGetItem)
    __ns_set_helper("mem_has_item", memHasItem)
    __ns_set_helper("mem_remove_item", memRemoveItem)
end

-- UserGameSettings tutorial state is RobloxScript-gated; emulate the flags.
do
    local tutorialState = {}
    local function tutorialSet(self, id, value)
        tutorialState[tostring(id)] = value and true or false
    end
    local function tutorialGet(self, id)
        return tutorialState[tostring(id)] == true
    end
    __ns_set_helper("tutorial_set", tutorialSet)
    __ns_set_helper("tutorial_get", tutorialGet)
end

-- RakNet packet helpers (native send/receive hooks live in raknet_api.cpp).
do
    local function normalizeRakNetPayload(data, priority, reliability, channel)
        if type(data) == "table" and rawget(data, "Data") ~= nil then
            local opts = data
            data = opts.Data
            if priority == nil then priority = opts.Priority end
            if reliability == nil then reliability = opts.Reliability end
            if channel == nil then channel = opts.OrderingChannel or opts.Channel end
        end
        local s
        if type(data) == "string" then
            s = data
        elseif type(data) == "buffer" then
            s = buffer.tostring(data)
        elseif type(data) == "table" then
            local n = #data
            local chars = table.create(n)
            for i = 1, n do
                local v = data[i]
                if type(v) ~= "number" or v % 1 ~= 0 or v < 0 or v > 255 then
                    error("raknet.send: byte array entries must be integers from 0 through 255", 0)
                end
                chars[i] = string.char(v)
            end
            s = table.concat(chars)
        else
            error("raknet.send: argument 1 must be a string, a buffer, an array of bytes or a packet options table", 0)
        end
        if #s == 0 then error("raknet.send: the packet payload is empty", 0) end
        if #s > 65536 then error("raknet.send: the packet payload is too large", 0) end
        local function intArg(x, def, lo, hi, name)
            if x == nil then x = def end
            if type(x) ~= "number" or x % 1 ~= 0 or x < lo or x > hi then
                error("raknet.send: " .. name .. " must be an integer from " .. tostring(lo) .. " through " .. tostring(hi), 0)
            end
            return x
        end
        priority = intArg(priority, 2, 0, 3, "priority")
        reliability = intArg(reliability, 3, 0, 7, "reliability")
        channel = intArg(channel, 0, 0, 31, "channel")
        return s, priority, reliability, channel
    end
    __ns_set_helper("raknet_prepare_send", normalizeRakNetPayload)
    local function makeRakNetPacket(s, priority, reliability, channel, broadcast, receipt)
        local p = {
            Size = #s,
            Length = #s,
            AsString = s,
            AsBuffer = buffer.fromstring(s),
            Priority = priority,
            Reliability = reliability,
            OrderingChannel = channel,
            Channel = channel,
            Broadcast = broadcast,
            Receipt = receipt,
        }
        p.Data = p.AsBuffer
        if #s > 0 then
            local id = string.byte(s, 1)
            p.PacketId = id
            p.Id = id
            p.ID = id
            p.PacketID = id
        end
        local asArray = nil
        setmetatable(p, {
            __index = function(_, k)
                if k == "AsArray" then
                    if asArray == nil then
                        asArray = table.create(#s)
                        for i = 1, #s do asArray[i] = string.byte(s, i) end
                    end
                    return asArray
                end
                return nil
            end,
        })
        return p
    end
    __ns_set_helper("raknet_make_packet", makeRakNetPacket)
    local function dispatchRakNetHook(fn, pkt)
        task.spawn(function()
            local ok, err = xpcall(fn, debug.traceback, pkt)
            if not ok then warn("[bewst.me] raknet hook error: " .. tostring(err)) end
        end)
    end
    __ns_set_helper("raknet_dispatch", dispatchRakNetHook)
    local function findRakNetRoots()
        local ok, nc = pcall(function() return realGame:GetService("NetworkClient") end)
        if not ok or typeof(nc) ~= "Instance" then return nil end
        local rep = nil
        local ok2, kids = pcall(function() return nc:GetChildren() end)
        if ok2 then
            for _, c in ipairs(kids) do rep = c; break end
        end
        return nc, rep
    end
    __ns_set_helper("raknet_net_roots", findRakNetRoots)
end

-- Script-visible game stays the real DataModel Instance. Lua dispatcher
-- wrappers are installed by C++ into the VM's cached Instance metamethod
-- slots so FlowVM/Luraph fingerprinting still sees the native closures, while
-- HttpGet/HttpPost, hookmetamethod and yielding Instance methods work.
do
    local function runGameNamecallHook(hook, method, self, ...)
        local st = hookThreadState()
        local prevMethod, prevDepth = st.currentMethod, st.hookDepth or 0
        st.currentMethod = method
        st.hookDepth = prevDepth + 1
        local res = table.pack(hook(self, ...))
        st.currentMethod = prevMethod
        st.hookDepth = prevDepth
        return table.unpack(res, 1, res.n)
    end
    local function runGameIndexHook(hook, self, key)
        local st = hookThreadState()
        local prevDepth = st.hookDepth or 0
        st.hookDepth = prevDepth + 1
        local res = table.pack(hook(self, key))
        st.hookDepth = prevDepth
        return table.unpack(res, 1, res.n)
    end
    local function renderstepTrack(method, ...)
        if method == "BindToRenderStep" then
            local name, priority, fn = ...
            nsRuntime.renderSteps[name] = {
                Name = name, Priority = priority, Function = fn,
                Thread = coroutine.running() or coroutine.create(function() end),
            }
        elseif method == "UnbindFromRenderStep" then
            local name = ...
            nsRuntime.renderSteps[name] = nil
        end
    end
    __ns_set_helper("renderstep_track", renderstepTrack)
    __ns_set_helper("run_game_index_hook", runGameIndexHook)
    local nativeInstanceIndex = __ns_instance_index_original
    local function rawGetService(inst, name)
        local method = nativeInstanceIndex(inst, "GetService")
        return method(inst, name)
    end
    __ns_set_helper("raw_get_service", rawGetService)
    local function getServiceMethod(self, name)
        if type(name) ~= "string" then
            error("GetService expects a string", 2)
        end
        if name == "CoreGui" then
            local id = 8
            if getthreadidentity then
                local okid, v = pcall(getthreadidentity)
                if okid and type(v) == "number" then id = v end
            end
            if id < 6 then return nil end
        end
        local oldHi, oldLo, tlsPtr, engHi, engLo = 0, 0, 0, 0, 0)NSLUA";
static const char* kBootstrapChunk2 = R"NSLUA(
        if __ns_service_caps_push then oldHi, oldLo, tlsPtr, engHi, engLo = __ns_service_caps_push() end
        local ok, res = pcall(rawGetService, self, name)
        if __ns_service_caps_pop then __ns_service_caps_pop(oldHi, oldLo, tlsPtr, engHi, engLo) end
        if ok and res ~= nil then return res end
        if name == "CoreGui" and type(__ns_find_coregui) == "function" then
            local cok, cg = pcall(__ns_find_coregui)
            if cok and cg ~= nil then return cg end
        end
        if ok then return res end
        error(res, 0)
    end
    __ns_set_helper("get_service_method", getServiceMethod)
    local function normalizeObjectUrl(value)
        if type(value) == "number" then
            return string.format("rbxassetid://%d", value)
        elseif type(value) == "string" then
            if string.match(value, "^%d+$") then
                return "rbxassetid://" .. value
            end
            return value
        end
        error("GetObjects expects an asset id or URL string", 2)
    end
    local function loadObjects(value)
        local url = normalizeObjectUrl(value)
        local svc = realGame:GetService("InsertService")
        local success, result = pcall(function() return svc:LoadLocalAsset(url) end)
        if not success then error(result, 2) end
        if type(result) == "string" then error(result, 2) end
        if result == nil then return {} end
        return { result }
    end
    local function getObjectsImpl(a, b)
        local value = a
        if b ~= nil and (a == realGame or typeof(a) == "Instance") then value = b end
        return loadObjects(value)
    end
    local function getObjectsListImpl(self, urls)
        if type(urls) ~= "table" then error("GetObjectsList expects an array of URLs", 2) end
        local out = {}
        for i = 1, #urls do out[i] = loadObjects(urls[i]) end
        return out
    end
    __ns_set_helper("get_objects_impl", getObjectsImpl)
    __ns_set_helper("get_objects_list_impl", getObjectsListImpl)
    getobjects = function(value) return loadObjects(value) end
    get_objects = getobjects
    GetObjects = getObjectsImpl
    local function dispatchNamecallDefault(self, method, ...)
        if method == "GetObjects" or method == "GetObjectsAsync" or method == "GetObjectsAllOrNone" then
            return getObjectsImpl(self, ...)
        elseif method == "GetObjectsList" then
            return getObjectsListImpl(self, ...)
        end
        if self == realGame then
            if method == "HttpGet" or method == "HttpGetAsync" then
                return nsHttpGet(self, ...)
            elseif method == "HttpPost" or method == "HttpPostAsync" then
                return nsHttpPost(self, ...)
            elseif method == "GetService" then
                return getServiceMethod(self, ...)
            end
        elseif method == "PromptAllowInventoryReadAccess" then
            if __ns_is_avatar_editor and __ns_is_avatar_editor(self) then
                error("The current thread cannot call 'PromptAllowInventoryReadAccess' (lacking capability AssetRead)", 2)
            end
        end
        if nativeSetNamecallMethod then nativeSetNamecallMethod(method) end
        if origInstanceNamecall then return origInstanceNamecall(self, ...) end
        return nil
    end
    local function instanceNamecall(self, ...)
        local method = nativeGetNamecallMethod()
        if method == nil then
            if origInstanceNamecall then return origInstanceNamecall(self, ...) end
            return nil
        end
        if method == "BindToRenderStep" or method == "UnbindFromRenderStep" then
            pcall(renderstepTrack, method, ...)
        end
        local hook = nsRuntime.namecallHook
        if hook ~= nil then
            local st = hookThreadState()
            local prevMethod, prevDepth = st.currentMethod, st.hookDepth or 0
            st.currentMethod = method
            st.hookDepth = prevDepth + 1
            if nativeSetNamecallMethod then nativeSetNamecallMethod(method) end
            -- Invoke the hook directly (no pcall) so errors keep their real
            -- originating frame; a pcall wrapper would rethrow from here and
            -- change debug.info/error-fingerprint results in game threads.
            local res = table.pack(hook(self, ...))
            st.currentMethod = prevMethod
            st.hookDepth = prevDepth
            if nativeSetNamecallMethod then nativeSetNamecallMethod(method) end
            return table.unpack(res, 1, res.n)
        end
        return dispatchNamecallDefault(self, method, ...)
    end
    local function instanceIndex(self, key)
        if key == "GetObjects" or key == "GetObjectsAsync" or key == "GetObjectsAllOrNone" then
            return getObjectsImpl
        end
        if self == realGame then
            if key == "HttpGet" or key == "HttpGetAsync" then
                return nsHttpGet
            elseif key == "HttpPost" or key == "HttpPostAsync" then
                return nsHttpPost
            end
        end
        local hook = nsRuntime.indexHook
        if hook ~= nil then
            local st = hookThreadState()
            local prevDepth = st.hookDepth or 0
            st.hookDepth = prevDepth + 1
            local res = table.pack(hook(self, key))
            st.hookDepth = prevDepth
            return table.unpack(res, 1, res.n)
        end
        return origInstanceIndex(self, key)
    end
    __ns_set_helper("instance_namecall_wrapper", instanceNamecall)

    checkcaller = function()
        if (hookThreadState().hookDepth or 0) > 0 then return false end
        return nativeCheckCaller()
    end
    getnamecallmethod = function()
        local cur = hookThreadState().currentMethod
        if cur then return cur end
        return nativeGetNamecallMethod()
    end

    local namecallRefPrev = setmetatable({}, { __mode = "k" })
    local indexRefPrev = setmetatable({}, { __mode = "k" })
    local function isInstanceLike(obj)
        return obj == realGame or typeof(obj) == "Instance"
    end
    hookmetamethod = function(obj, method, fn)
        if type(method) == "string" and type(fn) == "function" and isInstanceLike(obj) then
            if method == "__namecall" then
                local restored = namecallRefPrev[fn]
                if restored ~= nil then
                    nsRuntime.namecallHook = restored or nil
                    return fn
                end
                local prevHook = nsRuntime.namecallHook
                local ref = function(...)
                    if prevHook then return prevHook(...) end
                    local cur = hookThreadState().currentMethod
                    local m = cur or nativeGetNamecallMethod()
                    local a = table.pack(...)
                    if m and a.n > 0 and a[1] ~= nil then
                        return dispatchNamecallDefault(a[1], m, table.unpack(a, 2, a.n))
                    end
                    if nativeSetNamecallMethod then nativeSetNamecallMethod(cur) end
                    if origInstanceNamecall then return origInstanceNamecall(...) end
                    return nil
                end
                namecallRefPrev[ref] = prevHook or false
                nsRuntime.namecallHook = fn
                return ref
            elseif method == "__index" then
                local restored = indexRefPrev[fn]
                if restored ~= nil then
                    nsRuntime.indexHook = restored or nil
                    if nativeSetGameIndexHook then nativeSetGameIndexHook(restored or nil) end
                    return fn
                end
                local prevHook = nsRuntime.indexHook
                local ref = function(...)
                    if prevHook then return prevHook(...) end
                    if nativeArmIndexBypass then nativeArmIndexBypass() end
                    return origInstanceIndex(...)
                end
                indexRefPrev[ref] = prevHook or false
                nsRuntime.indexHook = fn
                if nativeSetGameIndexHook then nativeSetGameIndexHook(fn) end
                return ref
            end
        end
        return nativeHookMetamethod(obj, method, fn)
    end
end
gethui = function()
    if nsRuntime.gethuiCached ~= nil then return nsRuntime.gethuiCached end
    local result = nil
    local ok, cg = false, nil
    if __ns_get_service then
        ok, cg = pcall(__ns_get_service, realGame, 'CoreGui')
    end
    if not (ok and cg) then
        ok, cg = pcall(function() return realGame:GetService('CoreGui') end)
    end
    if ok and cg then
        if cloneref then
            local cloned = cloneref(cg)
            if cloned then result = cloned end
        end
        if result == nil then result = cg end
    end
    if result == nil then
        local okp, pg = pcall(function()
            local players = realGame:GetService('Players')
            local lp = players and players.LocalPlayer
            return lp and lp:FindFirstChildOfClass('PlayerGui')
        end)
        if okp and pg then
            if cloneref then
                local cloned = cloneref(pg)
                if cloned then result = cloned end
            end
            if result == nil then result = pg end
        end
    end
    if result == nil then result = workspace end
    nsRuntime.gethuiCached = result
    return result
end
get_hidden_gui = gethui

-- Luarmor loader bridge: lets protected scripts use the standard lrm_load_script
-- entrypoint while resolving loader IDs through the official v3 endpoint.
if lrm_load_script == nil then
    lrm_load_script = function(hash)
        if type(hash) ~= "string" or hash == "" then
            error("lrm_load_script expects a loader id string", 2)
        end
        local src, err = game:HttpGet("https://api.luarmor.net/files/v3/loaders/" .. hash .. ".lua")
        if type(src) ~= "string" or #src == 0 then)NSLUA";
static const char* kBootstrapChunk3 = R"NSLUA(
            error("Luarmor loader download failed: " .. tostring(err), 2)
        end
        local callerEnv = getfenv(2)
        local fn, cerr = loadstring(src, "=luarmor_loader")
        if type(fn) ~= "function" then
            error("Luarmor loader compile failed: " .. tostring(cerr), 2)
        end
        if type(callerEnv) == "table" then
            setfenv(fn, callerEnv)
        end
        return fn()
    end
end

if getcallingscript == nil then
    function getcallingscript() return nil end
end

-- ProtoProxy debugging support (debug.getproto inactive results, debug.info).
do
    local proxyMt = {}
    proxyMt.__call = function() end
    proxyMt.__index = __ns_proto_index
    proxyMt.__tostring = function() return "ProtoProxy" end
    proxyMt.__metatable = false
    __ns_set_proto_mt(proxyMt)
end

-- Drawing API (native Direct2D overlay renderer)
do
    local live = setmetatable({}, { __mode = "k" })
    local function vec2(x, y)
        x = tonumber(x) or 0
        y = tonumber(y) or 0
        return Vector2.new(x, y)
    end
    local function color3(r, g, b)
        return Color3.fromRGB(r or 255, g or 255, b or 255)
    end
    local function colorParts(c)
        if typeof(c) == "Color3" then return c.R, c.G, c.B end
        if type(c) == "table" and c.R ~= nil then return tonumber(c.R) or 0, tonumber(c.G) or 0, tonumber(c.B) or 0 end
        error("expected Color3", 3)
    end
    local function vecParts(v)
        if typeof(v) == "Vector2" then return v.X, v.Y end
        if type(v) == "table" and v.X ~= nil then return tonumber(v.X) or 0, tonumber(v.Y) or 0 end
        error("expected Vector2", 3)
    end
    local function numberValue(v, name)
        local n = tonumber(v)
        if n == nil or n ~= n or n == math.huge or n == -math.huge then
            error("expected a finite number for " .. tostring(name), 3)
        end
        return n
    end
    local kindProps = {
        Line = {
            Visible = false, ZIndex = 0, Transparency = 0, Color = color3(255,255,255),
            Thickness = 1, From = vec2(0,0), To = vec2(0,0),
        },
        Text = {
            Visible = false, ZIndex = 0, Transparency = 0, Color = color3(255,255,255),
            Text = "", Center = false, Size = 16, Font = 0, Outline = false,
            OutlineColor = color3(0,0,0), Position = vec2(0,0),
        },
        Image = {
            Visible = false, ZIndex = 0, Transparency = 0, Color = color3(255,255,255),
            Data = "", Size = vec2(0,0), Position = vec2(0,0), Rounding = 0,
        },
        Circle = {
            Visible = false, ZIndex = 0, Transparency = 0, Color = color3(255,255,255),
            NumSides = 64, Radius = 0, Position = vec2(0,0), Thickness = 1, Filled = false,
        },
        Square = {
            Visible = false, ZIndex = 0, Transparency = 0, Color = color3(255,255,255),
            Size = vec2(0,0), Position = vec2(0,0), Thickness = 1, Filled = false,
        },
        Quad = {
            Visible = false, ZIndex = 0, Transparency = 0, Color = color3(255,255,255),
            PointA = vec2(0,0), PointB = vec2(0,0), PointC = vec2(0,0), PointD = vec2(0,0),
            Thickness = 1, Filled = false,
        },
        Triangle = {
            Visible = false, ZIndex = 0, Transparency = 0, Color = color3(255,255,255),
            PointA = vec2(0,0), PointB = vec2(0,0), PointC = vec2(0,0), Thickness = 1, Filled = false,
        },
    }
    local vecFields = {
        Position = 1, Size = 2, From = 3, To = 4,
        PointA = 5, PointB = 6, PointC = 7, PointD = 8,
    }
    local numberFields = {
        ZIndex = 1, Transparency = 2, Thickness = 3, Radius = 4,
        Rounding = 6, Font = 7, NumSides = 8,
    }
    local boolFields = { Visible = 1, Filled = 2, Center = 3, Outline = 4 }
    local function destroyObject(obj)
        local st = live[obj]
        if not st or st.dead then return end
        st.dead = true
        live[obj] = nil
        pcall(__ns_draw_destroy, st.id)
    end
    local methods = {
        Destroy = function(self) destroyObject(self) end,
        Remove = function(self) destroyObject(self) end,
        destroy = function(self) destroyObject(self) end,
    }
    local mt = {}
    mt.__index = function(self, key)
        if key == "Destroy" or key == "Remove" or key == "destroy" then
            return methods[key]
        end
        local st = live[self]
        if not st or st.dead then
            if key == "__OBJECT_EXISTS" then return false end
            error("Drawing object has been destroyed", 2)
        end
        if key == "__OBJECT_EXISTS" then return true end
        if key == "TextBounds" and st.kind == "Text" then
            local x, y = __ns_draw_measure(st.id)
            return Vector2.new(x, y)
        end
        if st.props[key] ~= nil then return st.props[key] end
        error("invalid Drawing property: " .. tostring(key), 2)
    end
    mt.__newindex = function(self, key, value)
        local st = live[self]
        if not st or st.dead then error("Drawing object has been destroyed", 2) end
        if key == "TextBounds" or key == "__OBJECT_EXISTS" or st.props[key] == nil then
            error("invalid or read-only Drawing property: " .. tostring(key), 2)
        end
        if key == "Color" then
            local r, g, b = colorParts(value)
            st.props[key] = value
            __ns_draw_set_color(st.id, 1, r, g, b)
        elseif key == "OutlineColor" then
            local r, g, b = colorParts(value)
            st.props[key] = value
            __ns_draw_set_color(st.id, 2, r, g, b)
        elseif vecFields[key] and not (key == "Size" and st.kind == "Text") then
            local x, y = vecParts(value)
            st.props[key] = value
            __ns_draw_set_vec(st.id, vecFields[key], x, y)
        elseif key == "Size" and st.kind == "Text" then
            local n = numberValue(value, key)
            st.props[key] = n
            __ns_draw_set_number(st.id, 5, n)
        elseif numberFields[key] then
            local n = numberValue(value, key)
            if key == "Transparency" and (n < 0 or n > 1) then error("Transparency must be between 0 and 1", 2) end
            if key == "Font" and (n < 0 or n > 3) then error("Font must be between 0 and 3", 2) end
            if key == "NumSides" and (n < 3 or n > 4096) then error("NumSides must be between 3 and 4096", 2) end
            st.props[key] = n
            __ns_draw_set_number(st.id, numberFields[key], n)
        elseif boolFields[key] then
            if type(value) ~= "boolean" then error("expected boolean for " .. tostring(key), 2) end
            st.props[key] = value
            __ns_draw_set_bool(st.id, boolFields[key], value)
        elseif key == "Text" then
            if type(value) ~= "string" then error("expected string for Text", 2) end
            st.props[key] = value
            __ns_draw_set_string(st.id, 1, value)
        elseif key == "Data" then
            if type(value) ~= "string" then error("expected string for Data", 2) end
            st.props[key] = value
            __ns_draw_set_string(st.id, 2, value)
        else
            error("invalid Drawing property: " .. tostring(key), 2)
        end
    end
    mt.__tostring = function(self)
        local st = live[self]
        if st then return "Drawing(" .. tostring(st.kind) .. ")" end
        return "Drawing(destroyed)"
    end
    mt.__metatable = "Drawing"
    local DrawingLib = { Fonts = { UI = 0, System = 1, Plex = 2, Monospace = 3 } }
    function DrawingLib.new(kind)
        if type(kind) ~= "string" or kindProps[kind] == nil then
            error("invalid Drawing type", 2)
        end
        local id = __ns_draw_create(kind)
        if not id or id == 0 then error("failed to create Drawing object", 2) end
        local props = {}
        for k, v in pairs(kindProps[kind]) do props[k] = v end
        local obj = newproxy(true)
        local pmt = getmetatable(obj)
        for k, v in pairs(mt) do pmt[k] = v end
        live[obj] = { id = id, kind = kind, props = props, dead = false }
        return obj
    end
    function DrawingLib.setcaptureexcluded(v)
        __ns_draw_set_capture_excluded(v == true)
    end
    function DrawingLib.iscaptureexcluded()
        return __ns_draw_is_capture_excluded() == true
    end
    Drawing = DrawingLib
    function isrenderobj(obj)
        local st = live[obj]
        return st ~= nil and not st.dead
    end
    function getrenderproperty(obj, prop)
        if not isrenderobj(obj) then return nil end
        local ok, value = pcall(function() return obj[prop] end)
        if not ok then return nil end
        return value
    end
    function setrenderproperty(obj, prop, value)
        if not isrenderobj(obj) then return end
        if type(prop) ~= "string" then return end
        pcall(function() obj[prop] = value end)
    end
    function cleardrawcache()
        pcall(__ns_draw_clear)
        local objs = {}
        for k in pairs(live) do objs[#objs + 1] = k end
        for _, k in ipairs(objs) do
            local st = live[k]
            if st then st.dead = true end
            live[k] = nil
        end
    end
end

-- WebSocket API (WinHTTP-backed implementation, events polled on the task scheduler)
do
    local function makeEvent()
        local listeners = {}
        local waiters = {}
        local ev = {}
        function ev:Connect(fn)
            listeners[#listeners + 1] = fn
            local conn = { Connected = true }
            function conn:Disconnect()
                if not self.Connected then return end
                self.Connected = false
                for i, f in ipairs(listeners) do if f == fn then table.remove(listeners, i); break end end
            end
            return conn
        end
        function ev:Once(fn)
            local conn
            conn = self:Connect(function(...)
                if conn then conn:Disconnect() end)NSLUA";
static const char* kBootstrapChunk4 = R"NSLUA(
                fn(...)
            end)
            return conn
        end
        function ev:Fire(...)
            local snapshot = {}
            for i, f in ipairs(listeners) do snapshot[i] = f end
            for _, f in ipairs(snapshot) do
                local ok, err = pcall(f, ...)
                if not ok then warn("[bewst.me] websocket event error: " .. tostring(err)) end
            end
            if #waiters > 0 then
                local ws = waiters
                waiters = {}
                for _, co in ipairs(ws) do
                    local ok, err = coroutine.resume(co, ...)
                    if not ok then warn("[bewst.me] websocket waiter error: " .. tostring(err)) end
                end
            end
        end
        function ev:Wait()
            local co = coroutine.running()
            waiters[#waiters + 1] = co
            local results = table.pack(coroutine.yield())
            return table.unpack(results, 1, results.n)
        end
        return ev
    end
    local wsmt = {}
    wsmt.__index = wsmt
    function wsmt:Send(msg, isBinary)
        if self._closed then error("WebSocket is closed") end
        local ok, err = __ns_ws_send(self._handle, tostring(msg), isBinary == true)
        if not ok then error(tostring(err)) end
    end
    function wsmt:Close(code, reason)
        if self._closed then return end
        self._closed = true
        self._closeFired = true
        pcall(__ns_ws_close, self._handle)
        self.OnClose:Fire()
    end
    local function ensurePoller()
        if nsRuntime.wsPollerRunning then return end
        nsRuntime.wsPollerRunning = true
        nsRuntime.wsSockets = setmetatable({}, { __mode = "k" })
        task.spawn(function()
            while true do
                task.wait(0.02)
                local socks = nsRuntime.wsSockets
                if socks then
                    for sock in pairs(socks) do
                        if sock._closed then
                            socks[sock] = nil
                        else
                            while true do
                                local kind, data, binary = __ns_ws_poll(sock._handle)
                                if kind == 0 then break end
                                if kind == 1 then
                                    sock.OnMessage:Fire(data, binary)
                                elseif kind == 2 or kind == 3 then
                                    sock._closed = true
                                    if not sock._closeFired then
                                        sock._closeFired = true
                                        sock.OnClose:Fire()
                                    end
                                    pcall(__ns_ws_close, sock._handle)
                                    socks[sock] = nil
                                    break
                                end
                            end
                        end
                    end
                end
            end
        end)
    end
    local WS = {}
    function WS.connect(url)
        ensurePoller()
        local handle, err = __ns_ws_open(tostring(url))
        if not handle then error(tostring(err or "WebSocket connection failed")) end
        local obj = setmetatable({
            Url = tostring(url), OnMessage = makeEvent(), OnClose = makeEvent(),
            _closed = false, _closeFired = false, _handle = handle,
        }, wsmt)
        nsRuntime.wsSockets[obj] = true
        return obj
    end
    WebSocket = WS
    websocket = WS
end

-- Instance/GC/script enumeration helpers (real Lua GC heap scans)
do
    local function nativeInstances(mode)
        local ok, list = pcall(__ns_scan_instances, mode)
        if ok and type(list) == "table" then return list end
        return {}
    end

    function getnilinstances()
        local out = {}
        for _, v in ipairs(nativeInstances(1)) do
            if v ~= realGame then
                local okd, desc = pcall(function() return v:IsDescendantOf(realGame) end)
                if not (okd and desc) then out[#out + 1] = v end
            end
        end
        return out
    end

    function getinstances()
        local out, seen = {}, {}
        local function add(v)
            if type(v) == 'userdata' and seen[v] == nil then
                seen[v] = true
                out[#out + 1] = v
            end
        end
        for _, v in ipairs(nativeInstances(0)) do add(v) end
        -- Instance userdata that were never pushed into Lua (for example
        -- LocalPlayer before its first access) still exist in the DataModel;
        -- merge the game tree so getinstances covers every engine instance
        -- that currently has a wrapper or lives in the tree.
        local okd, desc = pcall(function() return realGame:GetDescendants() end)
        if okd and type(desc) == 'table' then
            for _, v in ipairs(desc) do add(v) end
        end
        return out
    end

    function getgc(includeTables)
        return __ns_scan_gc(includeTables == true)
    end

    function filtergc(kind, options, single)
        options = options or {}
        local source = __ns_scan_gc(true)
        local out = {}
        local ignoreExec = options.IgnoreExecutor
        if ignoreExec == nil then ignoreExec = true end
        local function valuesEqual(a, b)
            if type(a) == "number" and type(b) == "number" then
                if a ~= a and b ~= b then return true end
                return a == b
            end
            return a == b
        end
        local function listContainsValue(list, needle)
            if type(list) ~= "table" then return false end
            for _, v in pairs(list) do if valuesEqual(v, needle) then return true end end
            return false
        end
        for _, obj in ipairs(source) do
            local typ = type(obj)
            local ok = (kind == "function" and typ == "function") or (kind == "table" and typ == "table")
            if ok and kind == "function" and ignoreExec then
                local okex, ex = pcall(isexecutorclosure, obj)
                if okex and ex then ok = false end
            end
            if ok and options.Name ~= nil then
                if kind == "function" then
                    local okn, n = pcall(debug.info, obj, "n")
                    if not okn or n ~= options.Name then ok = false end
                else
                    local okn, n = pcall(function() return obj.Name end)
                    if not okn or n ~= options.Name then ok = false end
                end
            end
            if ok and options.Hash ~= nil then
                if kind ~= "function" then ok = false
                else
                    local okh, h = pcall(getfunctionhash, obj)
                    if not okh or h ~= options.Hash then ok = false end
                end
            end
            if ok and options.Constants ~= nil then
                local okc, cs = pcall(debug.getconstants, obj)
                if not okc or type(cs) ~= "table" then ok = false
                else
                    local cs2 = {}
                    for _, cv in pairs(cs) do cs2[#cs2 + 1] = cv end
                    for _, want in ipairs(options.Constants) do
                        if not listContainsValue(cs2, want) then ok = false; break end
                    end
                end
            end
            if ok and options.Upvalues ~= nil then
                local oku, us = pcall(debug.getupvalues, obj)
                if not oku or type(us) ~= "table" then ok = false
                else
                    for _, want in ipairs(options.Upvalues) do
                        if not listContainsValue(us, want) then ok = false; break end
                    end
                end
            end
            if ok and kind == "table" then
                if options.KeyValuePairs ~= nil then
                    for k, v in pairs(options.KeyValuePairs) do
                        if not valuesEqual(rawget(obj, k), v) then ok = false; break end
                    end
                end
                if ok and options.Keys ~= nil then
                    for _, want in ipairs(options.Keys) do
                        local found = false
                        for k in pairs(obj) do if valuesEqual(k, want) then found = true; break end end
                        if not found then ok = false; break end
                    end
                end
                if ok and options.Values ~= nil then
                    for _, want in ipairs(options.Values) do
                        local found = false
                        for _, v in pairs(obj) do if valuesEqual(v, want) then found = true; break end end
                        if not found then ok = false; break end
                    end
                end
                if ok and options.Metatable ~= nil then
                    local okm, mt = pcall(getrawmetatable, obj)
                    if not okm or mt ~= options.Metatable then ok = false end
                end
            end
            if ok then out[#out + 1] = obj end
        end
        if single then return out[1] end
        return out
    end

    local function isScript(v, allowScriptClass)
        local ok, cls = pcall(function() return v.ClassName end)
        if not ok then return false end
        return cls == "ModuleScript" or cls == "LocalScript" or (allowScriptClass and cls == "Script")
    end

    local function isClientScript(v)
        local ok, cls = pcall(function() return v.ClassName end)
        if not ok then return false end
        if cls == "LocalScript" or cls == "ModuleScript" then return true end
        if cls == "Script" then
            local okr, rc = pcall(function() return v.RunContext end)
            return okr and rc == Enum.RunContext.Client
        end
        return false
    end

    local function isUnderCoreService(v)
        local ok, coreGui = pcall(function() return realGame.CoreGui end))NSLUA";
static const char* kBootstrapChunk5 = R"NSLUA(
        if ok and coreGui then
            local okd, d = pcall(function() return v:IsDescendantOf(coreGui) end)
            if okd and d then return true end
        end
        local ok2, corePackages = pcall(function() return realGame.CorePackages end)
        if ok2 and corePackages then
            local okd, d = pcall(function() return v:IsDescendantOf(corePackages) end)
            if okd and d then return true end
        end
        return false
    end

    local function isRunnableScript(v)
        local ok, cls = pcall(function() return v.ClassName end)
        if not ok then return false end
        if cls ~= "LocalScript" and cls ~= "Script" then return false end
        local okd, dis = pcall(function() return v.Disabled end)
        if okd and dis then return false end
        if cls == "Script" then
            local okr, rc = pcall(function() return v.RunContext end)
            if okr and rc ~= Enum.RunContext.Client then return false end
        end
        -- Only scripts with compiled bytecode and a live script thread are running.
        local okb, bc = pcall(getscriptbytecode, v)
        if not okb or type(bc) ~= "string" or #bc == 0 then return false end
        if __ns_script_is_running and not __ns_script_is_running(v) then return false end
        return true
    end

    function getscripts()
        local out = {}
        for _, v in ipairs(nativeInstances(2)) do
            if isClientScript(v) and not isUnderCoreService(v) then out[#out + 1] = v end
        end
        return out
    end

    function getloadedmodules()
        return nativeInstances(3)
    end

    function getrunningscripts()
        local preferred, scripts = {}, {}
        for _, v in ipairs(nativeInstances(4)) do
            local ok, cls = pcall(function() return v.ClassName end)
            if ok and (cls == "LocalScript" or cls == "Script") and isRunnableScript(v) then
                if cls == "LocalScript" then preferred[#preferred + 1] = v
                else scripts[#scripts + 1] = v end
            end
        end
        for i = 1, #scripts do preferred[#preferred + 1] = scripts[i] end
        return preferred
    end
end

-- Real signal connections, callbacks, and engine-backed Signal objects
do
    local connAction = __ns_conn_action
    local connScan = __ns_conn_scan

    local function buildConnectionProxy(rec)
        local reg = getreg()
        local st = {
            node = rec.node, slot = rec.slot, graph = rec.graph,
            kind = rec.kind, dead = false, consumed = rec.consumed == true,
            once = rec.once == true, disabled = rec.enabled == false,
            foreign = rec.foreign == true, luaConn = rec.lua == true,
            func = nil, thread = nil, dbg = rec,
        }
        if not st.foreign and st.luaConn then
            if type(rec.valueRef) == "number" and rec.valueRef > 0 then
                local f = reg[rec.valueRef]
                if type(f) == "function" then st.func = f end
            end
            if type(rec.threadRef) == "number" and rec.threadRef > 0 then
                local th = reg[rec.threadRef]
                if type(th) == "thread" then st.thread = th end
            end
        end
        local function isEnabled()
            if st.dead or st.consumed or st.disabled then return false end
            local ok, res = pcall(connAction, st.node, st.graph, st.slot, 5)
            if ok and res == false then return false end
            return true
        end
        local function runConnection(args, deferred)
            if not isEnabled() then return end
            local fn, th = st.func, st.thread
            local isWait = st.kind == 1 and th ~= nil
            if not isWait and fn == nil then return end
            if isWait then
                st.dead = true
                if st.once then st.consumed = true end
                -- The engine's Wait call owns the slot and removes it when the
                -- thread resumes; do not free it manually here.
                if deferred then
                    nativeTaskDefer(coroutine.resume, th, table.unpack(args, 1, args.n))
                else
                    local ok, err = coroutine.resume(th, table.unpack(args, 1, args.n))
                    if not ok then warn("[bewst.me] signal waiter error: " .. tostring(err)) end
                end
                return
            end
            if st.once then
                st.consumed = true
                st.dead = true
                pcall(connAction, st.node, st.graph, st.slot, 4)
            end
            if deferred then
                nativeTaskDefer(fn, table.unpack(args, 1, args.n))
            else
                nativeTaskSpawn(fn, table.unpack(args, 1, args.n))
            end
        end
        local methods = {}
        function methods:Fire(...) runConnection(table.pack(...), false) end
        function methods:Defer(...) runConnection(table.pack(...), true) end
        function methods:Disconnect()
            if st.dead then return end
            st.dead = true
            pcall(connAction, st.node, st.graph, st.slot, 3)
        end
        function methods:Disable()
            if st.dead then return end
            st.disabled = true
            pcall(connAction, st.node, st.graph, st.slot, 1)
        end
        function methods:Enable()
            if st.dead then return end
            st.disabled = false
            pcall(connAction, st.node, st.graph, st.slot, 2)
        end
        local proxy = {}
        setmetatable(proxy, {
            __index = function(_, k)
                if k == "Enabled" then return isEnabled() end
                if k == "ForeignState" then return st.foreign end
                if k == "LuaConnection" then return st.luaConn end
                if k == "Function" then
                    if st.dead or st.foreign then return nil end
                    return st.func
                end
                if k == "Thread" then
                    if st.dead or st.foreign then return nil end
                    return st.thread
                end
                if k == "__dbg" then return st.dbg end
                return methods[k]
            end,
            __tostring = function() return "Connection" end,
            __metatable = "Connection",
        })
        return proxy
    end

    function getconnections(sig)
        if typeof(sig) ~= "RBXScriptSignal" then
            error("expected RBXScriptSignal", 2)
        end
        local probe = sig:Connect(function() end)
        local ok, records = pcall(connScan, sig, probe)
        pcall(function() probe:Disconnect() end)
        if not ok then error(records, 2) end
        local out = {}
        if type(records) == "table" then
            for i, rec in ipairs(records) do
                out[i] = buildConnectionProxy(rec)
            end
        end
        return out
    end

    function firesignal(sig, ...)
        if typeof(sig) ~= "RBXScriptSignal" then
            error("expected RBXScriptSignal", 2)
        end
        -- BindableEvent.Event is an engine signal: invoking its owning
        -- BindableEvent lets the engine dispatch every connection, including
        -- those owned by Actor VMs, with native argument/thread semantics.
        local args = table.pack(...)
        local okInfo, inst, eventName, className = pcall(__ns_signal_info, sig)
        local bindable = okInfo and typeof(inst) == "Instance" and className == "BindableEvent" and eventName == "Event"
        local conns = getconnections(sig)
        if bindable then
            local hasForeign = false
            for _, c in ipairs(conns) do
                if c.ForeignState then hasForeign = true break end
            end
            if hasForeign then
                local okFire = pcall(function() inst:Fire(table.unpack(args, 1, args.n)) end)
                if okFire then return end
            end
        end
        for _, c in ipairs(conns) do
            if c.Enabled then
                c:Fire(table.unpack(args, 1, args.n))
            end
        end
    end

    getcallbackmember = getcallbackvalue

    Signal = {
        new = function()
            local be = Instance.new("BindableEvent")
            local obj = {}
            function obj:Connect(fn) return be.Event:Connect(fn) end
            function obj:Once(fn) return be.Event:Once(fn) end
            function obj:Wait() return be.Event:Wait() end
            function obj:Fire(...) return firesignal(be.Event, ...) end
            return obj
        end,
    }

    function getsignalargumentsinfo(sig)
        if typeof(sig) ~= "RBXScriptSignal" then error("expected RBXScriptSignal", 2) end
        local ok, info = pcall(__ns_signal_args, sig)
        if ok and type(info) == "table" and #info > 0 then return info end
        return { { Name = "arg1", Type = "Variant" } }
    end
    function getsignalarguments(sig)
        local info = getsignalargumentsinfo(sig)
        local out = {}
        for i, v in ipairs(info) do out[i] = v.Type end
        return out
    end
    local signalWhitelistEntries = {
        { Event = "OnClientEvent", Parent = "RemoteEvent" },
        { Event = "OnServerEvent", Parent = "RemoteEvent" },
        { Event = "OnClientInvoke", Parent = "RemoteFunction" },
        { Event = "OnServerInvoke", Parent = "RemoteFunction" },
        { Event = "OnClientEvent", Parent = "UnreliableRemoteEvent" },
        { Event = "OnServerEvent", Parent = "UnreliableRemoteEvent" },
        { Event = "MouseActionReplicated", Parent = "ClickDetector" },
        { Event = "Triggered", Parent = "ProximityPrompt" },
        { Event = "TriggerEnded", Parent = "ProximityPrompt" },
    }
    local function signalInfo(sig)
        if typeof(sig) ~= "RBXScriptSignal" then return nil end
        local ok, inst, eventName, className = pcall(__ns_signal_info, sig)
        if not ok or typeof(inst) ~= "Instance" or type(eventName) ~= "string" then return nil end)NSLUA";
static const char* kBootstrapChunk6 = R"NSLUA(
        return inst, eventName, className
    end
    local function signalIsReplicable(inst, eventName, className)
        if className == "Workspace" or className == "DataModel" then return false end
        return true
    end
    function getsignalwhitelist()
        local out = {}
        for i, v in ipairs(signalWhitelistEntries) do
            out[i] = { Event = v.Event, Parent = v.Parent }
        end
        return out
    end
    function cansignalreplicate(sig)
        if typeof(sig) ~= "RBXScriptSignal" then error("expected RBXScriptSignal", 2) end
        local inst, eventName, className = signalInfo(sig)
        if not inst then return false end
        return signalIsReplicable(inst, eventName, className)
    end
    function replicatesignal(sig, ...)
        if typeof(sig) ~= "RBXScriptSignal" then error("expected RBXScriptSignal", 2) end
        local inst, eventName, className = signalInfo(sig)
        if not inst or not signalIsReplicable(inst, eventName, className) then
            error("failed to replicate signal " .. tostring(eventName or "?"), 2)
        end
        local ok, err = pcall(__ns_replicate_signal, sig, ...)
        if not ok then error("failed to replicate signal: " .. tostring(err), 2) end
    end
    get_signal_whitelist = getsignalwhitelist
    get_signal_arguments = getsignalarguments
    get_signal_arguments_info = getsignalargumentsinfo
    can_signal_replicate = cansignalreplicate
    issignalreplicateable = cansignalreplicate
    is_signal_replicateable = cansignalreplicate
    replicate_signal = replicatesignal
    replicateevent = replicatesignal

    local function xmlEscape(s)
        s = tostring(s)
        s = s:gsub("&", "&amp;"):gsub("<", "&lt;"):gsub(">", "&gt;")
        s = s:gsub('"', "&quot;"):gsub("'", "&apos;")
        return s
    end
    local function xmlNum(v)
        v = tonumber(v) or 0
        if v ~= v or v == math.huge or v == -math.huge then return "0" end
        if math.floor(v) == v and math.abs(v) < 1e15 then return string.format("%d", v) end
        return string.format("%.17g", v)
    end
    local function xmlRef(inst, refs)
        local r = refs and refs[inst]
        if not r then return nil end
        return "<Ref name=\"Value\">" .. xmlEscape(r) .. "</Ref>"
    end
    local function xmlValue(tag, name, v, refs)
        if tag == "string" then
            return "<string name=\"" .. xmlEscape(name) .. "\">" .. xmlEscape(tostring(v)) .. "</string>"
        elseif tag == "ProtectedString" then
            return "<ProtectedString name=\"" .. xmlEscape(name) .. "\"><![CDATA[" .. tostring(v):gsub("]]>", "]]]]><![CDATA[>") .. "]]></ProtectedString>"
        elseif tag == "bool" then
            return "<bool name=\"" .. xmlEscape(name) .. "\">" .. (v and "true" or "false") .. "</bool>"
        elseif tag == "float" or tag == "double" then
            return "<" .. tag .. " name=\"" .. xmlEscape(name) .. "\">" .. xmlNum(v) .. "</" .. tag .. ">"
        elseif tag == "int" or tag == "int64" then
            return "<" .. tag .. " name=\"" .. xmlEscape(name) .. "\">" .. string.format("%d", math.floor(tonumber(v) or 0)) .. "</" .. tag .. ">"
        elseif tag == "token" then
            local val = v
            if typeof(v) == "EnumItem" then val = v.Value end
            if type(val) ~= "number" then return "" end
            return "<token name=\"" .. xmlEscape(name) .. "\">" .. string.format("%d", math.floor(val)) .. "</token>"
        elseif tag == "Vector3" then
            return "<Vector3 name=\"" .. xmlEscape(name) .. "\"><X>" .. xmlNum(v.X) .. "</X><Y>" .. xmlNum(v.Y) .. "</Y><Z>" .. xmlNum(v.Z) .. "</Z></Vector3>"
        elseif tag == "Vector2" then
            return "<Vector2 name=\"" .. xmlEscape(name) .. "\"><X>" .. xmlNum(v.X) .. "</X><Y>" .. xmlNum(v.Y) .. "</Y></Vector2>"
        elseif tag == "Color3" then
            return "<Color3 name=\"" .. xmlEscape(name) .. "\"><R>" .. xmlNum(v.R) .. "</R><G>" .. xmlNum(v.G) .. "</G><B>" .. xmlNum(v.B) .. "</B></Color3>"
        elseif tag == "Color3uint8" then
            local r = math.clamp(math.floor((tonumber(v.R) or 0) * 255 + 0.5), 0, 255)
            local g = math.clamp(math.floor((tonumber(v.G) or 0) * 255 + 0.5), 0, 255)
            local b = math.clamp(math.floor((tonumber(v.B) or 0) * 255 + 0.5), 0, 255)
            local packed = 0xFF000000 + r * 65536 + g * 256 + b
            return "<Color3uint8 name=\"" .. xmlEscape(name) .. "\">" .. string.format("%d", packed) .. "</Color3uint8>"
        elseif tag == "UDim2" then
            return "<UDim2 name=\"" .. xmlEscape(name) .. "\"><XS>" .. xmlNum(v.X.Scale) .. "</XS><XO>" .. string.format("%d", math.floor(v.X.Offset)) ..
                "</XO><YS>" .. xmlNum(v.Y.Scale) .. "</YS><YO>" .. string.format("%d", math.floor(v.Y.Offset)) .. "</YO></UDim2>"
        elseif tag == "UDim" then
            return "<UDim name=\"" .. xmlEscape(name) .. "\"><S>" .. xmlNum(v.Scale) .. "</S><O>" .. string.format("%d", math.floor(v.Offset)) .. "</O></UDim>"
        elseif tag == "CoordinateFrame" then
            local ok, cf = pcall(function() return v.CFrame end)
            local frame = ok and cf or v
            local c = table.pack(frame:GetComponents())
            local out = { "<CoordinateFrame name=\"" .. xmlEscape(name) .. "\">" }
            local labels = { "X", "Y", "Z", "R00", "R01", "R02", "R10", "R11", "R12", "R20", "R21", "R22" }
            for i, label in ipairs(labels) do
                out[#out + 1] = "<" .. label .. ">" .. xmlNum(c[i]) .. "</" .. label .. ">"
            end
            out[#out + 1] = "</CoordinateFrame>"
            return table.concat(out)
        elseif tag == "NumberRange" then
            return "<NumberRange name=\"" .. xmlEscape(name) .. "\"><Min>" .. xmlNum(v.Min) .. "</Min><Max>" .. xmlNum(v.Max) .. "</Max></NumberRange>"
        elseif tag == "BrickColor" then
            local okn, num = pcall(function() return v.Number end)
            if okn and num ~= nil then
                return "<BrickColor name=\"" .. xmlEscape(name) .. "\">" .. string.format("%d", math.floor(num)) .. "</BrickColor>"
            end
            return ""
        elseif tag == "Ref" then
            local ref = refs and refs[v]
            if not ref then return "" end
            return "<Ref name=\"" .. xmlEscape(name) .. "\">" .. xmlEscape(ref) .. "</Ref>"
        end
        return ""
    end
    local propDefsCache = {}
    local function propDefsFor(inst)
        local cls = tostring(inst.ClassName)
        local cacheKey = cls
        if propDefsCache[cacheKey] then return propDefsCache[cacheKey] end
        local defs = {}
        local function add(prop, xmlName, tag)
            defs[#defs + 1] = { prop = prop, xmlName = xmlName or prop, tag = tag }
        end
        add("Name", "Name", "string")
        if inst:IsA("BasePart") then
            add("Anchored", "Anchored", "bool")
            add("CanCollide", "CanCollide", "bool")
            add("CanTouch", "CanTouch", "bool")
            add("CanQuery", "CanQuery", "bool")
            add("CanAutoAssignAudioCollision", "CanAutoAssignAudioCollision", "bool")
            add("CastShadow", "CastShadow", "bool")
            add("Transparency", "Transparency", "float")
            add("Reflectance", "Reflectance", "float")
            add("CFrame", "CFrame", "CoordinateFrame")
            add("Size", "size", "Vector3")
            add("Color", "Color3uint8", "Color3uint8")
            add("Material", "Material", "token")
            add("TopSurface", "TopSurface", "token")
            add("BottomSurface", "BottomSurface", "token")
            if cls == "Part" or inst:IsA("Part") then
                add("Shape", "shape", "token")
            end
            if inst:IsA("MeshPart") then
                add("MeshId", "MeshId", "string")
                add("TextureID", "TextureID", "string")
                add("DoubleSided", "DoubleSided", "bool")
            end
        end
        if inst:IsA("Script") or inst:IsA("LocalScript") or inst:IsA("ModuleScript") or inst:IsA("CoreScript") then
            add("Source", "Source", "ProtectedString")
            if not inst:IsA("ModuleScript") or cls == "ModuleScript" then
                local okdis, dis = pcall(function() return inst.Disabled end)
                if okdis then add("Disabled", "Disabled", "bool") end
            end
        end
        if inst:IsA("Script") then add("RunContext", "RunContext", "token") end
        if inst:IsA("IntValue") or inst:IsA("NumberValue") then
            add("Value", "Value", cls == "IntValue" and "int" or "double")
        elseif inst:IsA("BoolValue") then
            add("Value", "Value", "bool")
        elseif inst:IsA("StringValue") then
            add("Value", "Value", "string")
        elseif inst:IsA("ObjectValue") then
            add("Value", "Value", "Ref")
        elseif inst:IsA("BrickColorValue") then
            add("Value", "Value", "BrickColor")
        elseif inst:IsA("Color3Value") then
            add("Value", "Value", "Color3")
        elseif inst:IsA("Vector3Value") then
            add("Value", "Value", "Vector3")
        end
        if inst:IsA("Model") then
            add("PrimaryPart", "PrimaryPart", "Ref")
            add("WorldPivot", "WorldPivotData", "CoordinateFrame")
        end
        if inst:IsA("Attachment") then
            add("CFrame", "CFrame", "CoordinateFrame")
            add("Visible", "Visible", "bool")
        end
        if inst:IsA("Camera") then
            add("CFrame", "CFrame", "CoordinateFrame")
            add("Focus", "Focus", "CoordinateFrame")
            add("FieldOfView", "FieldOfView", "float")
        end
        if inst:IsA("Decal") or inst:IsA("Texture") then
            add("Texture", "Texture", "string")
            add("Transparency", "Transparency", "float")
            add("Color3", "Color3", "Color3")
            if inst:IsA("Decal") then add("Face", "Face", "token") end)NSLUA";
static const char* kBootstrapChunk7 = R"NSLUA(
        end
        if inst:IsA("Sound") then
            add("SoundId", "SoundId", "string")
            add("Volume", "Volume", "float")
            add("Looped", "Looped", "bool")
            add("PlaybackSpeed", "PlaybackSpeed", "float")
            add("Playing", "Playing", "bool")
        end
        if inst:IsA("Animation") then add("AnimationId", "AnimationId", "string") end
        if inst:IsA("ClickDetector") then
            add("MaxActivationDistance", "MaxActivationDistance", "float")
            add("CursorIcon", "CursorIcon", "string")
        end
        if inst:IsA("ProximityPrompt") then
            add("ActionText", "ActionText", "string")
            add("ObjectText", "ObjectText", "string")
            add("HoldDuration", "HoldDuration", "float")
            add("MaxActivationDistance", "MaxActivationDistance", "float")
            add("Enabled", "Enabled", "bool")
            add("RequiresLineOfSight", "RequiresLineOfSight", "bool")
            add("KeyboardKeyCode", "KeyboardKeyCode", "token")
            add("GamepadKeyCode", "GamepadKeyCode", "token")
        end
        if inst:IsA("Light") then
            if cls == "PointLight" or cls == "SpotLight" or cls == "SurfaceLight" then
                add("Brightness", "Brightness", "float")
                add("Color", "Color", "Color3")
                add("Range", "Range", "float")
                add("Shadows", "Shadows", "bool")
                add("Enabled", "Enabled", "bool")
            end
        end
        if inst:IsA("ParticleEmitter") then
            add("Enabled", "Enabled", "bool")
            add("Rate", "Rate", "float")
            add("Lifetime", "Lifetime", "NumberRange")
            add("Speed", "Speed", "NumberRange")
            add("Color", "Color", "Color3")
        end
        if inst:IsA("GuiObject") then
            add("Visible", "Visible", "bool")
            add("Size", "Size", "UDim2")
            add("Position", "Position", "UDim2")
            add("AnchorPoint", "AnchorPoint", "Vector2")
            add("BackgroundColor3", "BackgroundColor3", "Color3")
            add("BackgroundTransparency", "BackgroundTransparency", "float")
            add("BorderSizePixel", "BorderSizePixel", "int")
            add("BorderColor3", "BorderColor3", "Color3")
            add("Rotation", "Rotation", "float")
            add("ZIndex", "ZIndex", "int")
            add("ClipsDescendants", "ClipsDescendants", "bool")
            add("LayoutOrder", "LayoutOrder", "int")
        end
        if inst:IsA("TextLabel") or inst:IsA("TextButton") or inst:IsA("TextBox") then
            add("Text", "Text", "string")
            add("TextColor3", "TextColor3", "Color3")
            add("TextSize", "TextSize", "float")
            add("TextTransparency", "TextTransparency", "float")
            add("Font", "Font", "token")
            add("TextScaled", "TextScaled", "bool")
            add("TextWrapped", "TextWrapped", "bool")
        end
        if inst:IsA("LuaSourceContainer") then
            local exists = false
            for _, d in ipairs(defs) do if d.prop == "Source" then exists = true break end end
            if not exists then add("Source", "Source", "ProtectedString") end
        end
        propDefsCache[cacheKey] = defs
        return defs
    end
    function saveinstance(inst, opts)
        local root = inst
        local options = opts
        if typeof(root) ~= "Instance" then
            if type(root) == "table" and options == nil then
                options = root
                root = nil
            elseif root == nil then
                root = nil
            elseif type(root) ~= "table" then
                error("expected Instance or options table", 2)
            end
        end
        if type(options) ~= "table" then options = {} end
        if root == nil then root = options.Object end
        if root == nil then root = realGame end
        if typeof(root) ~= "Instance" then error("expected Instance", 2) end

        local isModel = options.IsModel
        if isModel == nil then
            isModel = root ~= realGame and not root:IsA("DataModel")
        end
        local fname = options.FilePath or options.Path or options.FileName or (isModel and "saveinstance.rbxmx" or "saveinstance.rbxlx")
        fname = tostring(fname)
        if fname == "" then fname = isModel and "saveinstance.rbxmx" or "saveinstance.rbxlx" end
        fname = fname:gsub('[\\/:*?"<>|]', "_")
        local lower = fname:lower()
        if not (lower:sub(-6) == ".rbxlx" or lower:sub(-5) == ".rbxl" or lower:sub(-6) == ".rbxmx" or lower:sub(-5) == ".rbxm") then
            fname = fname .. (isModel and ".rbxmx" or ".rbxlx")
        end

        local ignoreClasses = {}
        for _, name in ipairs({ "Terrain" }) do ignoreClasses[name] = true end
        if type(options.IgnoreList) == "table" then
            for _, name in ipairs(options.IgnoreList) do
                if type(name) == "string" then ignoreClasses[name] = true end
            end
        end
        local ignoreProps = {}
        if type(options.IgnoreProperties) == "table" then
            for k, v in pairs(options.IgnoreProperties) do
                if type(k) == "string" and v then ignoreProps[k] = true end
                if type(v) == "string" then ignoreProps[v] = true end
            end
        end
        local nullify = options.NullifyScripts == true
        local decompileEnabled = options.Decompile
        if decompileEnabled == nil then decompileEnabled = options.DecompileScripts end
        if decompileEnabled == nil then
            if options.noscripts ~= nil then decompileEnabled = not options.noscripts else decompileEnabled = true end
        end
        local sourceCache = type(options.SourceCache) == "table" and options.SourceCache or {}
        local decompileCache = {}

        local refs = {}
        local counter = 0
        local function assignRefs(v, depth)
            if depth > 512 or refs[v] then return end
            counter = counter + 1
            refs[v] = "RBX" .. tostring(counter)
            local ok, children = pcall(function() return v:GetChildren() end)
            if ok then
                for _, ch in ipairs(children) do assignRefs(ch, depth + 1) end
            end
        end
        assignRefs(root, 0)

        local chunks = {
            "<roblox xmlns:xmime=\"http://www.w3.org/2005/05/xmlmime\" xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\" xsi:noNamespaceSchemaLocation=\"http://www.roblox.com/roblox.xsd\" version=\"4\">",
            "<Meta name=\"ExplicitAutoJoints\">true</Meta>",
            "<External>null</External><External>nil</External>",
        }
        local function getScriptSource(v, depth)
            if nullify then return "" end
            local cached = sourceCache[v]
            if type(cached) == "string" then return cached end
            local okp, prop = pcall(function() return v.Source end)
            if okp and type(prop) == "string" and #prop > 0 then return prop end
            if decompileEnabled and decompile ~= nil then
                local key = v
                local okh, h = pcall(getscripthash, v)
                if okh and type(h) == "string" then key = h end
                if decompileCache[key] ~= nil then return decompileCache[key] end
                local okd, d = pcall(decompile, v)
                if okd and type(d) == "string" then
                    decompileCache[key] = d
                    if options.scriptcache ~= false then sourceCache[v] = d end
                    return d
                end
            end
            return okp and type(prop) == "string" and prop or ""
        end
        local function serialize(v, depth)
            if depth > 512 then return end
            local cls = tostring(v.ClassName)
            if ignoreClasses[cls] then return end
            local isScript = v:IsA("Script") or v:IsA("LocalScript") or v:IsA("ModuleScript") or v:IsA("CoreScript")
            chunks[#chunks + 1] = "<Item class=\"" .. xmlEscape(cls) .. "\" referent=\"" .. xmlEscape(refs[v] or "") .. "\"><Properties>"
            local defs = propDefsFor(v)
            for _, d in ipairs(defs) do
                if not ignoreProps[d.prop] and not ignoreProps[d.xmlName] then
                    local value, ok
                    if d.prop == "Source" and isScript then
                        value = getScriptSource(v, depth)
                        ok = true
                    else
                        ok, value = pcall(function() return v[d.prop] end)
                    end
                    if ok and value ~= nil then
                        local piece = xmlValue(d.tag, d.xmlName, value, refs)
                        if piece and piece ~= "" then chunks[#chunks + 1] = piece end
                    end
                end
            end
            chunks[#chunks + 1] = "</Properties>"
            local ok, children = pcall(function() return v:GetChildren() end)
            if ok then
                for _, ch in ipairs(children) do serialize(ch, depth + 1) end
            end
            chunks[#chunks + 1] = "</Item>"
        end
        if root:IsA("DataModel") then
            local ok, children = pcall(function() return root:GetChildren() end)
            if ok then
                for _, ch in ipairs(children) do serialize(ch, 1) end
            end
        else
            serialize(root, 0)
        end
        chunks[#chunks + 1] = "</roblox>"
        local ok, err = pcall(function() writefile(fname, table.concat(chunks)) end)
        if not ok then error(err, 2) end
        return fname
    end

    -- Actors, comm channels, run_on_actor, isparallel
    local commChannels = {}
    local commCounter = 0
    local actorThreadStates = setmetatable({}, { __mode = "k" })
    local function actorThreadState()
        local co = coroutine.running()
        local st = actorThreadStates[co]
        if not st then st = { parallel = false }; actorThreadStates[co] = st end)NSLUA";
static const char* kBootstrapChunk8 = R"NSLUA(
        return st
    end
    function isparallel()
        local st = actorThreadStates[coroutine.running()]
        return st ~= nil and st.parallel == true
    end
    checkparallel = isparallel
    function getcurrentactor()
        local st = actorThreadStates[coroutine.running()]
        return st and st.actor or nil
    end
    function getactorfromthread(thread)
        if type(thread) ~= "thread" then error("expected thread", 2) end
        local st = actorThreadStates[thread]
        return st and st.actor or nil
    end

    function getactors()
        local ok, list = pcall(__ns_scan_instances, 5)
        if ok and type(list) == "table" then return list end
        return {}
    end
    function create_comm_channel()
        commCounter = commCounter + 1
        local id = 100000 + commCounter
        local be = Instance.new("BindableEvent")
        local channel = { Event = be.Event, _bindable = be }
        function channel:Fire(...)
            return be:Fire(...)
        end
        commChannels[id] = channel
        return id, channel
    end
    function get_comm_channel(id)
        return commChannels[id]
    end
    local function deepCopyForActor(v, seen)
        if type(v) ~= "table" then return v end
        if v == game then return v end
        if typeof(v) == "Instance" then return v end
        if seen[v] ~= nil then return seen[v] end
        local c = {}
        seen[v] = c
        for k, val in pairs(v) do
            c[k] = deepCopyForActor(val, seen)
        end
        return c
    end
    function run_on_actor(actor, code, ...)
        if typeof(actor) ~= "Instance" then error("expected Actor", 2) end
        if actor.ClassName ~= "Actor" then error("expected Actor", 2) end
        if type(code) ~= "string" or code == "" then error("expected non-empty source string", 2) end
        local args = table.pack(...)
        local seen = {}
        local copied = {}
        for i = 1, args.n do copied[i] = deepCopyForActor(args[i], seen) end
        local env = {}
        setmetatable(env, { __index = getgenv() })
        local actorTask = {}
        for k, v in pairs(task) do actorTask[k] = v end
        actorTask.desynchronize = function() actorThreadState().parallel = true end
        actorTask.synchronize = function() actorThreadState().parallel = false end
        env.task = actorTask
        task.spawn(function()
            local st = actorThreadState()
            st.actor = actor
            st.parallel = false
            local fn, err = loadstring(code, "=actor")
            if not fn then
                st.actor = nil
                warn("[bewst.me] run_on_actor compile error: " .. tostring(err))
                return
            end
            setfenv(fn, env)
            local ok, e = xpcall(function()
                return fn(table.unpack(copied, 1, args.n))
            end, debug.traceback)
            st.parallel = false
            st.actor = nil
            if not ok then warn("[bewst.me] run_on_actor error: " .. tostring(e)) end
        end)
        return
    end
    runonactor = run_on_actor

    function getrendersteppedlist()
        local out = {}
        for _, v in pairs(nsRuntime.renderSteps) do out[#out + 1] = v end
        return out
    end
end

-- Task wrappers clear the namecall atom inherited by freshly spawned threads
-- so getnamecallmethod() does not leak across threads. They are C closures so
-- islclosure(task.spawn) remains false (matching the native task library).
do
    local nativeTask = task
    local nsTask = {}
    for k, v in pairs(nativeTask) do nsTask[k] = v end
    nsTask.spawn = newcclosure(function(fn, ...)
        local args = table.pack(...)
        return nativeTask.spawn(function()
            pcall(__ns_clear_namecall)
            return fn(table.unpack(args, 1, args.n))
        end)
    end)
    nsTask.defer = newcclosure(function(fn, ...)
        local args = table.pack(...)
        return nativeTask.defer(function()
            pcall(__ns_clear_namecall)
            return fn(table.unpack(args, 1, args.n))
        end)
    end)
    task = nsTask
end

-- Background GC keeper: weak-table cleanup otherwise depends on the engine
-- accumulating hundreds of MB of garbage, which can exceed short timeouts.
do
    local gcCollect = __ns_gc_collect
    if gcCollect then
        task.defer(function()
            local probe = setmetatable({}, { __mode = "v" })
            local function armProbe()
                probe[1] = {}
            end
            while true do
                task.wait(0.05)
                armProbe()
                local ok, triggered = pcall(gcCollect)
                if ok and triggered then
                    -- Drive the incremental collector to completion on this
                    -- coroutine's own tick so weak tables are cleared at a
                    -- yield boundary instead of mid-test.
                    local guard = 0
                    while probe[1] ~= nil and guard < 200000 do
                        local junk = table.create(16)
                        junk = nil
                        guard += 1
                    end
                end
                probe[1] = nil
            end
        end)
    end
end

-- TP Handler: throttles rapid TeleportService calls and can queue a script for
-- the next place, preventing crashes from repeated teleports.
do
    local state = { cooldown = 2.0, last = 0, pending = nil, pendingAt = 0, calls = 0, routed = 0 }
    local function svc()
        local ok, s = pcall(function() return game:GetService('TeleportService') end)
        return ok and s or nil
    end
    local function now() return os.clock() end
    local function cooling() return (now() - state.last) < state.cooldown end
    local function call(method, ...)
        local s = svc()
        if not s then return false, 'TeleportService unavailable' end
        local args = table.pack(...)
        if cooling() then
            state.pending = { method = method, args = args }
            state.pendingAt = now()
            state.routed = state.routed + 1
            return false, 'cooldown'
        end
        state.last = now()
        state.calls = state.calls + 1
        local ok, err = pcall(function() return s[method](s, table.unpack(args, 1, args.n)) end)
        if not ok then return false, err end
        return true, err
    end
    local tp = {}
    function tp.setCooldown(sec)
        sec = tonumber(sec)
        if sec and sec >= 0.25 then state.cooldown = math.min(sec, 30) end
        return state.cooldown
    end
    function tp.getCooldown() return state.cooldown end
    function tp.isCoolingDown() return cooling() end
    function tp.teleport(placeId, ...) return call('Teleport', placeId, ...) end
    function tp.teleportToPlaceInstance(placeId, instanceId, player, ...)
        return call('TeleportToPlaceInstance', placeId, instanceId, player, ...)
    end
    function tp.teleportAsync(placeId, players, options) return call('TeleportAsync', placeId, players, options) end
    function tp.teleportPartyAsync(placeId, players, options) return call('TeleportPartyAsync', placeId, players, options) end
    function tp.flush()
        local p = state.pending
        if not p then return false, 'no pending teleport' end
        if now() - state.pendingAt > 15 then
            state.pending = nil
            return false, 'pending teleport expired'
        end
        if cooling() then return false, 'cooldown' end
        state.pending = nil
        return call(p.method, table.unpack(p.args, 1, p.args.n))
    end
    function tp.cancelPending()
        local had = state.pending ~= nil
        state.pending = nil
        return had
    end
    function tp.getPending()
        local p = state.pending
        if not p then return nil end
        return { method = p.method, age = now() - state.pendingAt, args = table.clone(p.args) }
    end
    function tp.getState()
        return {
            cooldown = state.cooldown,
            cooling = cooling(),
            pending = state.pending ~= nil,
            pendingAge = state.pending and (now() - state.pendingAt) or 0,
            calls = state.calls,
            routed = state.routed,
        }
    end
    function tp.queueScript(script)
        if type(script) ~= 'string' or #script == 0 then return false end
        if type(queue_on_teleport) == 'function' then
            local ok = pcall(queue_on_teleport, script)
            return ok
        end
        return false
    end
    task.defer(function()
        while true do
            task.wait(0.25)
            if state.pending then
                if now() - state.pendingAt > 15 then
                    state.pending = nil
                elseif not cooling() then
                    pcall(tp.flush)
                end
            end
        end
    end)
    tphandler = tp
    pcall(function() getgenv().tphandler = tp end)
end

-- RakNet public surface: expose both spellings and standard enum tables.
do
    if type(raknet) == "table" then
        RakNet = raknet
        raknet.enabled = true
        raknet.priority = {
            IMMEDIATE = 0, VERY_HIGH = 0, HIGH = 1, MEDIUM = 2, NORMAL = 2, LOW = 3,
            IMMEDIATE_PRIORITY = 0, HIGH_PRIORITY = 1, MEDIUM_PRIORITY = 2, LOW_PRIORITY = 3,
        }
        raknet.reliability = {
            UNRELIABLE = 0, UNRELIABLE_SEQUENCED = 1, RELIABLE = 2, RELIABLE_ORDERED = 3,
            RELIABLE_SEQUENCED = 4, UNRELIABLE_WITH_ACK_RECEIPT = 5,
            RELIABLE_WITH_ACK_RECEIPT = 6, RELIABLE_ORDERED_WITH_ACK_RECEIPT = 7,
        }
        for _, name in ipairs({ "add_send_hook", "remove_send_hook", "add_receive_hook", "remove_receive_hook" }) do
            if type(raknet[name]) == "function" and getfenv()[name] == nil then
                getfenv()[name] = raknet[name]
            end
        end
    end
end
)NSLUA";
// MSVC rejects a single string literal over 16380 bytes, so the bootstrap is// stored in chunks and joined once on first use.
static const std::string& BootstrapSource() {
    static const std::string source =
        std::string(kBootstrapChunk1) + kBootstrapChunk2 + kBootstrapChunk3 + kBootstrapChunk4 + kBootstrapChunk5 + kBootstrapChunk6 + kBootstrapChunk7 + kBootstrapChunk8;
    return source;
}


const std::vector<std::pair<std::string, std::string>> kHelperDefs = {
    { "http_identity",
      "local place, job = '0', ''\n"
      "pcall(function() place = tostring(game.PlaceId) end)\n"
      "pcall(function() job = tostring(game.JobId) end)\n"
      "return place, job\n" },
    { "request_parse",
      "local opt = ...\n"
      "local rawUrl = opt.Url\n"
      "local urlOk = type(rawUrl) == 'string'\n"
      "local url = urlOk and rawUrl or ''\n"
      "local method = opt.Method\n"
      "if type(method) ~= 'string' then method = 'GET' end\n"
      "local body = opt.Body\n"
      "if type(body) ~= 'string' then body = '' end\n"
      "local h = {}\n"
      "if type(opt.Headers) == 'table' then\n"
      "  for k, v in pairs(opt.Headers) do\n"
      "    local kt, vt = type(k), type(v)\n"
      "    if (kt == 'string' or kt == 'number') and (vt == 'string' or vt == 'number' or vt == 'boolean') then\n"
      "      h[#h + 1] = tostring(k) .. ': ' .. tostring(v)\n"
      "    end\n"
      "  end\n"
      "end\n"
      "return url, method, body, table.concat(h, '\\r\\n'), urlOk and '1' or '0'\n" },
    { "gethui_impl",
      "local ok, coreGui = pcall(function() return game:GetService('CoreGui') end)\n"
      "if (not ok or not coreGui) and type(__ns_find_coregui) == 'function' then\n"
      "  local fok, found = pcall(__ns_find_coregui)\n"
      "  if fok and found then coreGui = found end\n"
      "end\n"
      "if not ok or not coreGui then\n"
      "  local pok, players = pcall(function() return game:GetService('Players') end)\n"
      "  if pok and players then coreGui = players:FindFirstChildOfClass('PlayerGui') end\n"
      "end\n"
      "if not coreGui then return workspace end\n"
      "if type(__ns_find_coregui) == 'function' then\n"
      "  local fok, cg = pcall(__ns_find_coregui)\n"
      "  if fok and cg then return cg end\n"
      "end\n"
      "return coreGui\n" },
    { "get_user_agent", "return 'Roblox/WinInet'\n" },
    { "get_local_player",
      "local ok, players = pcall(function() return game:GetService('Players') end)\n"
      "if not ok or not players then return nil end\n"
      "return players.LocalPlayer\n" },
    { "get_game", "return game\n" },
    { "index_prop",
      "local o, k = ...\n"
      "if o == nil then return nil end\n"
      "return o[k]\n" },
    { "safe_get_prop",
      "local o, k = ...\n"
      "local ok, v = pcall(function() return o[k] end)\n"
      "return ok, v\n" },
    { "get_tags_string",
      "local o = ...\n"
      "local t = o:GetTags()\n"
      "return table.concat(t, '\\0')\n" },
    { "get_attributes_string",
      "local o = ...\n"
      "local t = o:GetAttributes()\n"
      "local parts = {}\n"
      "for k, v in pairs(t) do parts[#parts + 1] = tostring(k) .. '=' .. tostring(v) end\n"
      "return table.concat(parts, '\\0')\n" },
    { "set_prop",
      "local o, k, v = ...\n"
      "if o == nil then return nil end\n"
      "o[k] = v\n"
      "return v\n" },
    { "call_method",
      "local o, m = ...\n"
      "local a = table.pack(select(3, ...))\n"
      "return o[m](o, table.unpack(a, 1, a.n))\n" },
    { "rawget_key",
      "local t, k = ...\n"
      "if type(t) ~= 'table' then return nil end\n"
      "return rawget(t, k)\n" },
    { "rawset_key_ok",
      "local t, k, v = ...\n"
      "local ok = pcall(rawset, t, k, v)\n"
      "return ok\n" },
    { "rawset_key",
      "local t, k, v = ...\n"
      "if type(t) ~= 'table' then return nil end\n"
      "rawset(t, k, v)\n"
      "return v\n" },
    { "table_build",
      "local a = table.pack(...)\n"
      "local t = {}\n"
      "for i = 1, a.n, 2 do t[a[i]] = a[i + 1] end\n"
      "return t\n" },
    { "make_vector",
      "local x, y, z = ...\n"
      "return Vector3.new(x, y, z)\n" },
    { "safe_get_service",
      "local inst, name = ...\n"
      "local ok, res = pcall(function()\n"
      "  local m = inst.GetService\n"
      "  if not m then return nil end\n"
      "  return m(inst, name)\n"
      "end)\n"
      "if ok then return res end\n"
      "return nil\n" },
    { "build_runtime_env",
      "local shared, gt, nativeGetRenv, cleanGetgenv, setCleanEnv = ...\n"
      "local env = {}\n"
      "for k, v in pairs(gt) do env[k] = v end\n"
      "local overrideNames = { loadstring = true, getfenv = true, setfenv = true, getgenv = true, getrenv = true, identifyexecutor = true, gethwid = true }\n"
      "for k, v in pairs(shared) do\n"
      "  if type(k) == 'string' and (rawget(env, k) == nil or overrideNames[k]) then env[k] = v end\n"
      "end\n"
      "env.getrenv = nativeGetRenv\n"
      "env.getgenv = cleanGetgenv\n"
      "env._G = env\n"
      "env._ENV = env\n"
      "setCleanEnv(env)\n"
      "return env\n" },
    { "new_script_env",
      "local shared = ...\n"
      "local env = {}\n"
      "for k, v in pairs(shared) do\n"
      "  if type(k) == 'string' then env[k] = v end\n"
      "end\n"
      "rawset(env, '_G', env)\n"
      "rawset(env, '_ENV', env)\n"
      "setmetatable(env, { __index = shared })\n"
      "return env\n" },
    { "hook_env_new",
      "local target = ...\n"
      "local env = {}\n"
      "env.__NS_TARGET = target\n"
      "return env\n" },
    { "new_blank_closure",
      "local n = ...\n"
      "local v1,v2,v3,v4,v5,v6,v7,v8 = n+1,n+2,n+3,n+4,n+5,n+6,n+7,n+8\n"
      "local v9,v10,v11,v12,v13,v14,v15,v16 = n+9,n+10,n+11,n+12,n+13,n+14,n+15,n+16\n"
      "local v17,v18,v19,v20,v21,v22,v23,v24 = n+17,n+18,n+19,n+20,n+21,n+22,n+23,n+24\n"
      "local v25,v26,v27,v28,v29,v30,v31,v32 = n+25,n+26,n+27,n+28,n+29,n+30,n+31,n+32\n"
      "return function() return v1+v2+v3+v4+v5+v6+v7+v8+v9+v10+v11+v12+v13+v14+v15+v16"
      "+v17+v18+v19+v20+v21+v22+v23+v24+v25+v26+v27+v28+v29+v30+v31+v32 end\n" },
    { "is_executor_env",
      "local env, shared = ...\n"
      "if env == shared then return true end\n"
      "local mt = getmetatable(env)\n"
      "return type(mt) == 'table' and mt.__index == shared\n" },
    { "get_enum_item",
      "local enumName, itemName = ...\n"
      "local e = Enum[enumName]\n"
      "if not e then return nil end\n"
      "return e[itemName]\n" },
    { "run_isolated_connection",
      "local fn, args = ...\n"
      "local co = coroutine.create(fn)\n"
      "local ok, err = coroutine.resume(co, table.unpack(args, 1, args.n))\n"
      "if not ok then warn('[bewst.me] signal callback error: ' .. tostring(err)) end\n" },
    { "get_prop",
      "local o, k = ...\n"
      "return o[k]\n" },
    // Engine instance userdata cache (registry table keyed by Instance* lightuserdata).
    { "find_instance_cache",
      "local reg = ...\n"
      "local best, bestCount = nil, 0\n"
      "for k, v in pairs(reg) do\n"
      "  if type(k) == 'userdata' and type(v) == 'table' then\n"
      "    local c = 0\n"
      "    for k2, v2 in pairs(v) do\n"
      "      if type(k2) == 'userdata' and type(v2) == 'userdata' then c = c + 1 end\n"
      "      if c >= 8 then break end\n"
      "    end\n"
      "    if c > bestCount then bestCount = c; best = v end\n"
      "  end\n"
      "end\n"
      "return best, bestCount\n" },
    { "make_script_env",
      "local target, gt = ...\n"
      "local env = {}\n"
      "rawset(env, 'script', target)\n"
      "setmetatable(env, { __index = gt })\n"
      "return env\n" },
    { "safe_call",
      "local f = ...\n"
      "local a = table.pack(select(2, ...))\n"
      "return pcall(f, table.unpack(a, 1, a.n))\n" },
    { "root_keep",
      "local a = table.pack(...)\n"
      "local r = __bewst_me_root\n"
      "if type(r) ~= 'table' then return 0 end\n"
      "for i = 1, a.n do r[#r + 1] = a[i] end\n"
      "return #r\n" },
    { "harvest_closures",
      "local n = ...\n"
      "local r = __bewst_me_root\n"
      "local t = {}\n"
      "for i = 1, n do t[i] = string.gmatch('abc', '.') end\n"
      "if type(r) == 'table' then for i = 1, n do r[#r + 1] = t[i] end end\n"
      "return table.unpack(t, 1, n)\n" },
    { "make_instance_proxy",
      "local target = ...\n"
      "local proxy = {}\n"
      "local mt = {}\n"
      "mt.__index = function(_, k)\n"
      "  local v = target[k]\n"
      "  if type(v) == 'function' then\n"
      "    return function(_, ...) return v(target, ...) end\n"
      "  end\n"
      "  return v\n"
      "end\n"
      "mt.__newindex = function(_, k, v) target[k] = v end\n"
      "mt.__tostring = function() return tostring(target) end\n"
      "rawset(proxy, '__ns_target', target)\n"
      "return setmetatable(proxy, mt)\n" },
    { "alloc_array_shell",
      "local n = ...\n"
      "return table.create(n)\n" },
    { "str_b64_begin",
      "__bewst_me_bstr = {}\n"
      "return 0\n" },
    { "str_b64_feed",
      "local t = __bewst_me_bstr\n"
      "if type(t) ~= 'table' then t = {}; __bewst_me_bstr = t end\n"
      "local a = table.pack(...)\n"
      "local n = #t\n"
      "for i = 1, a.n do t[n + i] = a[i] end\n"
      "return #t\n" },
    { "str_b64_finish",
      "local t = __bewst_me_bstr\n"
      "__bewst_me_bstr = nil\n"
      "local s = table.concat(t or {})\n"
      "local alpha = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/'\n"
      "local map = {}\n"
      "for i = 1, 64 do map[string.byte(alpha, i)] = i - 1 end\n"
      "local n = #s\n"
      "local pad = 0\n"
      "if n >= 2 and string.byte(s, n) == 61 then pad = pad + 1 end\n"
      "if n >= 3 and string.byte(s, n - 1) == 61 then pad = pad + 1 end\n"
      "local outLen = math.max(0, (n // 4) * 3 - pad)\n"
      "local out = buffer.create(outLen)\n"
      "local pos = 0\n"
      "for i = 1, n, 4 do\n"
      "  local a = map[string.byte(s, i)] or 0\n"
      "  local b = map[string.byte(s, i + 1)] or 0\n"
      "  local c = map[string.byte(s, i + 2)] or 0\n"
      "  local d = map[string.byte(s, i + 3)] or 0\n"
      "  local v = a * 262144 + b * 4096 + c * 64 + d\n"
      "  local x1 = (v // 65536) % 256\n"
      "  local x2 = (v // 256) % 256\n"
      "  local x3 = v % 256\n"
      "  if pos < outLen then buffer.writeu8(out, pos, x1); pos = pos + 1 end\n"
      "  if pos < outLen then buffer.writeu8(out, pos, x2); pos = pos + 1 end\n"
      "  if pos < outLen then buffer.writeu8(out, pos, x3); pos = pos + 1 end\n"
      "end\n"
      "return buffer.tostring(out)\n" },
    { "str_from_b64",
      "local s = ...\n"
      "local alpha = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/'\n"
      "local map = {}\n"
      "for i = 1, 64 do map[string.byte(alpha, i)] = i - 1 end\n"
      "local n = #s\n"
      "local pad = 0\n"
      "if n >= 2 and string.byte(s, n) == 61 then pad = pad + 1 end\n"
      "if n >= 3 and string.byte(s, n - 1) == 61 then pad = pad + 1 end\n"
      "local outLen = math.max(0, (n // 4) * 3 - pad)\n"
      "local out = buffer.create(outLen)\n"
      "local pos = 0\n"
      "for i = 1, n, 4 do\n"
      "  local a = map[string.byte(s, i)] or 0\n"
      "  local b = map[string.byte(s, i + 1)] or 0\n"
      "  local c = map[string.byte(s, i + 2)] or 0\n"
      "  local d = map[string.byte(s, i + 3)] or 0\n"
      "  local v = a * 262144 + b * 4096 + c * 64 + d\n"
      "  local x1 = (v // 65536) % 256\n"
      "  local x2 = (v // 256) % 256\n"
      "  local x3 = v % 256\n"
      "  if pos < outLen then buffer.writeu8(out, pos, x1); pos = pos + 1 end\n"
      "  if pos < outLen then buffer.writeu8(out, pos, x2); pos = pos + 1 end\n"
      "  if pos < outLen then buffer.writeu8(out, pos, x3); pos = pos + 1 end\n"
      "end\n"
      "return buffer.tostring(out)\n" },
};

// Keeps every argument rooted on the Lua stack while building a call vector.
struct ArgBuilder {
    size_t mark;
    std::vector<TValue> v;
    ArgBuilder() : mark(TopOff()) {}
    void pushTV(const TValue& tv) { PushTV(tv); v.push_back(tv); }
    void pushStr(const std::string& s) {
        PushString(s);
        uint64_t t = LTop();
        v.push_back(*(TValue*)(t - 16));
    }
    std::vector<TValue> take() { RestoreTopOff(mark); return v; }
};

} // namespace

bool EnsureEnvBuilt() {
    // Caller holds g_luaMutex.
    std::vector<TValue> res;
    std::string err;
    g_lua.runtimeEnv = 0;

    // Drop per-generation maps first so a new ScriptContext never sees stale
    // Lua pointers from a previous place/teleport.
    ResetClosureState();
    ResetCoreApiState();
    ResetDebugApiState();
    ResetInstanceApiState();
    ResetInstanceHooks();
    ResetSignalsApiState();
    ResetDrawingOverlay();

    // 0) Persistent root table for C++-owned Lua values.
    if (!RunSync("return {}", "=ns_root", g_lua.gt, {}, res, err) || res.empty() || res[0].tt != TT_TABLE) {
        logf("root build failed: %s", err.c_str());
        return false;
    }
    g_root = res[0].val;
    {
        ArgBuilder ab;
        ab.pushTV(tvObj(g_lua.gt, TT_TABLE));
        ab.pushTV(res[0]);
        std::vector<TValue> rr;
        if (!RunSync(kStoreRoot, "=ns_storeroot", g_lua.gt, ab.take(), rr, err)) {
            logf("store root failed: %s", err.c_str());
            return false;
        }
    }

    // 1) Executor environment inherits the real game globals.
    if (!RunSync("local gt = ...\n"
                 "local env = setmetatable({}, { __index = gt })\n"
                 "env._G = env\n"
                 "rawset(gt, '__bewst_me_env', env)\n"
                 "return env\n",
                 "=ns_env", g_lua.gt, { tvObj(g_lua.gt, TT_TABLE) }, res, err) ||
        res.empty() || res[0].tt != TT_TABLE) {
        logf("env build failed: %s", err.c_str());
        return false;
    }
    g_lua.env = res[0].val;

    // Expose the engine's real _G / shared tables through the real globals
    // table so getrenv() matches what game scripts see.
    if (g_lua.gt > 0x10000 && g_lua.L) {
        uint64_t L = (uint64_t)g_lua.L;
        uint64_t gs = SafeRd64(L + 0x20);
        if (gs > 0x10000) {
            TValue reg = *(TValue*)(gs + 0x620);
            if (reg.tt == TT_TABLE && reg.val > 0x10000) {
                std::vector<TValue> rr;
                std::string e2;
                RunSync("local gt, reg = ...\n"
                        "local g = rawget(reg, 2)\n"
                        "local s = rawget(reg, 4)\n"
                        "if type(g) == 'table' then rawset(gt, '_G', g) end\n"
                        "if type(s) == 'table' then rawset(gt, 'shared', s) end\n",
                        "=ns_gt_fields", g_lua.gt, { tvObj(g_lua.gt, TT_TABLE), reg }, rr, e2);
            }
        }
    }

    // 2) Lua helper closures used by native API functions.
    {
        std::lock_guard<std::recursive_mutex> hl(g_helpersMutex);
        g_helpers.clear();
    }
    auto addHelper = [&](const std::string& name, const std::string& body) {
        std::vector<TValue> hr;
        std::string src = "return function(...)\n" + body + "\nend\n";
        if (RunSync(src, ("=" + name).c_str(), g_lua.gt, {}, hr, err) && !hr.empty() && hr[0].tt == TT_FUNCTION) {
            {
                std::lock_guard<std::recursive_mutex> hl(g_helpersMutex);
                g_helpers[name] = hr[0].val;
            }
            RootClosures({ hr[0].val });
        } else {
            logf("helper %s failed: %s", name.c_str(), err.c_str());
        }
    };
    for (auto& def : kHelperDefs) addHelper(def.first, def.second);
    addHelper("list_build", kListBuildHelper);
    addHelper("list_append", kListAppendHelper);
    addHelper("response_build", kResponseBuildHelper);

    // Shared dispatcher proto used by hookfunction: function(...) return __NS_TARGET(...) end
    g_dispatchProto = 0;
    {
        std::vector<TValue> dr;
        if (RunSync("return function(...)\n  return (\"__NS_HOOK_TARGET_SLOT__\")(...)\nend\n", "=ns_dispatch", g_lua.gt, {}, dr, err) &&
            !dr.empty() && dr[0].tt == TT_FUNCTION) {
            g_dispatchProto = rd64(dr[0].val + R::Closure_Proto);
            RootClosures({ dr[0].val });
        } else {
            logf("dispatch proto build failed: %s", err.c_str());
        }
    }

    // 3) Harvest reusable C closures and Lua backup closures.
    g_closurePool.clear();
    g_luaClosurePool.clear();
    g_ourClosures.clear();
    if (!HarvestClosures(kFuncCount + 64)) return false;
    while (g_luaClosurePool.size() < 128) {
        int batch = (int)(std::min<size_t>(16, 128 - g_luaClosurePool.size()));
        std::vector<TValue> lr;
        std::string lsrc = "local n = ...; local t = {}; for i = 1, n do\n";
        for (int j = 1; j <= 32; ++j) lsrc += "local v" + std::to_string(j) + " = i\n";
        lsrc += "t[i] = function() return ";
        for (int j = 1; j <= 32; ++j) lsrc += (j > 1 ? " + " : "") + ("v" + std::to_string(j));
        lsrc += " end end return table.unpack(t)";
        if (!RunSync(lsrc, "=harvest_lua", g_lua.gt, { tvNum((double)batch) }, lr, err))
            break;
        std::vector<uint64_t> roots;
        for (auto& tv : lr) {
            if (roots.size() >= (size_t)batch) break;
            if (tv.tt == TT_FUNCTION && rd8(tv.val + R::Closure_IsC) == 0) {
                wr64(tv.val + R::Closure_Env, g_lua.env);
                g_luaClosurePool.push_back(tv.val);
                roots.push_back(tv.val);
            }
        }
        if (roots.empty()) break;
        RootClosures(roots);
    }

    // 4) Register native API functions in batches to keep stack usage small.
    size_t fi = 0, registered = 0;
    while (fi < kFuncCount) {
        ArgBuilder ab;
        ab.pushTV(tvObj(g_lua.env, TT_TABLE));
        int batch = 0;
        while (fi < kFuncCount && batch < 12) {
            uint64_t cl = TakeClosure(kFuncs[fi].fn);
            if (!cl) { ++fi; continue; }
            g_ourClosures.push_back(cl);
            ab.pushStr(kFuncs[fi].name);
            ab.pushTV(tvObj(cl, TT_FUNCTION));
            ++fi;
            ++batch;
            ++registered;
        }
        std::vector<TValue> rr;
        if (!RunSync(kRegisterHelper, "=ns_reg", g_lua.gt, ab.take(), rr, err)) {
            logf("register failed: %s", err.c_str());
            return false;
        }
    }
    size_t helperCount = 0;
    {
        std::lock_guard<std::recursive_mutex> hl(g_helpersMutex);
        helperCount = g_helpers.size();
    }
    logf("registered %zu functions into env (helpers=%zu)", registered, helperCount);
    RBXVM::InitRobloxBridge();
    {
        std::vector<TValue> br;
        if (!RunSync(BootstrapSource(), "=ns_bootstrap", g_lua.env, {}, br, err))
            logf("bootstrap failed: %s", err.c_str());
        else
            logf("bootstrap ok");
    }
    // Root all Lua helpers (including ones registered by bootstrap) after the
    // bootstrap chunk has returned to C++; rooting uses RunSync and must not
    // be called re-entrantly from inside the bootstrap coroutine.
    {
        std::vector<uint64_t> hv;
        {
            std::lock_guard<std::recursive_mutex> hl(g_helpersMutex);
            hv.reserve(g_helpers.size());
            for (auto& kv : g_helpers) hv.push_back(kv.second);
        }
        if (!hv.empty()) RootClosures(hv);
    }
    // Clean FlowAuth/Luraph runtime environment: real game Instance, native
    // stdlib/debug/task/pairs/typeof and executor APIs. FlowVM's anti-tamper
    // bootstrap fingerprints these and silently spins on proxy/wrapped globals.
    {
        logf("building runtime env");
        std::vector<TValue> fns;
        if (RunSync("local t = ...\n"
                    "return rawget(t, '__ns_native_getrenv'), rawget(t, '__ns_clean_getgenv'), rawget(t, '__ns_set_clean_env')\n",
                    "=ns_cleanfns", g_lua.gt, { tvObj(g_lua.env, TT_TABLE) }, fns, err) &&
            fns.size() >= 3 && fns[0].tt == TT_FUNCTION && fns[1].tt == TT_FUNCTION && fns[2].tt == TT_FUNCTION) {
            uint64_t runtimeBuilder = FindHelper("build_runtime_env");
            if (!runtimeBuilder) {
                logf("runtime env builder missing");
            } else {
                std::vector<TValue> ce;
                std::vector<TValue> args = {
                    tvObj(runtimeBuilder, TT_FUNCTION), tvObj(g_lua.env, TT_TABLE), tvObj(g_lua.gt, TT_TABLE),
                    fns[0], fns[1], fns[2]
                };
                if (RunSync("local build, shared, gt, nr, cg, sc = ...\n"
                            "return build(shared, gt, nr, cg, sc)\n",
                            "=ns_make_clean_env", g_lua.gt, args, ce, err) &&
                    !ce.empty() && ce[0].tt == TT_TABLE) {
                    g_lua.runtimeEnv = ce[0].val;
                    if (!RootLuaValue(ce[0])) logf("runtime env root failed");
                    logf("runtime env ok");
                } else {
                    logf("runtime env helper failed: %s", err.c_str());
                }
            }
        } else {
            logf("runtime env bridges missing: %s", err.c_str());
        }
    }
    logf("installing instance hooks");
    HarvestClosures(g_closurePool.size() + 8);
    if (!InstallInstanceHooks()) {
        logf("instance hooks install failed");
        return false;
    }
    return true;
}
