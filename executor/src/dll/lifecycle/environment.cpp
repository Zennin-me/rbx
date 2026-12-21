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
    "local a = table.pack(...); rawset(a[1], '__northstar_root', a[2]); return true";

static const char* kBootstrap = R"NSLUA(
local realGame = game
local nsHttpGet = ns_http_get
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
    currentMethod = nil, hookDepth = 0, namecallHook = nil, indexHook = nil }

cache = cache or {}
cache.invalidate = ns_cache_invalidate
cache.iscached = ns_cache_iscached
cache.replace = ns_cache_replace

-- Script-visible game stays the real DataModel Instance. Lua dispatcher
-- wrappers are installed by C++ into the VM's cached Instance metamethod
-- slots so FlowVM/Luraph fingerprinting still sees the native closures, while
-- HttpGet/HttpPost, hookmetamethod and yielding Instance methods work.
do
    local function runGameNamecallHook(hook, method, self, ...)
        local prevMethod, prevDepth = nsRuntime.currentMethod, nsRuntime.hookDepth or 0
        nsRuntime.currentMethod = method
        nsRuntime.hookDepth = prevDepth + 1
        local res = table.pack(pcall(hook, self, ...))
        nsRuntime.currentMethod = prevMethod
        nsRuntime.hookDepth = prevDepth
        if not res[1] then error(res[2], 0) end
        return table.unpack(res, 2, res.n)
    end
    local function runGameIndexHook(hook, self, key)
        local prevDepth = nsRuntime.hookDepth or 0
        nsRuntime.hookDepth = prevDepth + 1
        local res = table.pack(hook(self, key))
        nsRuntime.hookDepth = prevDepth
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
    local function rawGetService(inst, name)
        return inst.GetService(inst, name)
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
        local oldHi, oldLo, tlsPtr, engHi, engLo = 0, 0, 0, 0, 0
        if __ns_service_caps_push then oldHi, oldLo, tlsPtr, engHi, engLo = __ns_service_caps_push() end
        local ok, res = pcall(rawGetService, self, name)
        if __ns_service_caps_pop then __ns_service_caps_pop(oldHi, oldLo, tlsPtr, engHi, engLo) end
        if ok then return res end
        error(res, 0)
    end
    __ns_set_helper("get_service_method", getServiceMethod)
    local function dispatchNamecallDefault(self, method, ...)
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
            local prevMethod, prevDepth = nsRuntime.currentMethod, nsRuntime.hookDepth or 0
            nsRuntime.currentMethod = method
            nsRuntime.hookDepth = prevDepth + 1
            local res = table.pack(pcall(hook, self, ...))
            nsRuntime.currentMethod = prevMethod
            nsRuntime.hookDepth = prevDepth
            if nativeSetNamecallMethod then nativeSetNamecallMethod(method) end
            if not res[1] then error(res[2], 0) end
            return table.unpack(res, 2, res.n)
        end
        return dispatchNamecallDefault(self, method, ...)
    end
    local function instanceIndex(self, key)
        if self == realGame then
            if key == "HttpGet" or key == "HttpGetAsync" then
                return nsHttpGet
            elseif key == "HttpPost" or key == "HttpPostAsync" then
                return nsHttpPost
            end
        end
        local hook = nsRuntime.indexHook
        if hook ~= nil then
            local prevDepth = nsRuntime.hookDepth or 0
            nsRuntime.hookDepth = prevDepth + 1
            local res = table.pack(pcall(hook, self, key))
            nsRuntime.hookDepth = prevDepth
            if not res[1] then error(res[2], 0) end
            return table.unpack(res, 2, res.n)
        end
        return origInstanceIndex(self, key)
    end
    __ns_set_helper("instance_namecall_wrapper", instanceNamecall)

    checkcaller = function()
        if (nsRuntime.hookDepth or 0) > 0 then return false end
        return nativeCheckCaller()
    end
    getnamecallmethod = function()
        if nsRuntime.currentMethod then return nsRuntime.currentMethod end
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
                    local m = nsRuntime.currentMethod or nativeGetNamecallMethod()
                    local a = table.pack(...)
                    if m and a.n > 0 and a[1] ~= nil then
                        return dispatchNamecallDefault(a[1], m, table.unpack(a, 2, a.n))
                    end
                    if nativeSetNamecallMethod then nativeSetNamecallMethod(nsRuntime.currentMethod) end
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
            if cloned then return cloned end
        end
        return cg
    end
    local okp, pg = pcall(function()
        local players = realGame:GetService('Players')
        local lp = players and players.LocalPlayer
        return lp and lp:FindFirstChildOfClass('PlayerGui')
    end)
    if okp and pg then
        if cloneref then
            local cloned = cloneref(pg)
            if cloned then return cloned end
        end
        return pg
    end
    return workspace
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
        if type(src) ~= "string" or #src == 0 then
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

-- 0.751 removed the CoreGui Common.Constants module that legacy core tests
-- (UNC/sUNC getscriptclosure checks) still look up. Provide a compatible
-- empty-table module by cloning a real ModuleScript (with valid bytecode).
do
    local function ensureCompatConstants()
        local ok, res = pcall(function()
            local cg = nil
            if __ns_get_service then
                local okc, r = pcall(__ns_get_service, realGame, "CoreGui")
                if okc and r ~= nil then cg = r end
            end
            if not cg then
                local okc, r = pcall(function() return realGame:GetService("CoreGui") end)
                if okc then cg = r end
            end
            local rg = cg and cg:FindFirstChild("RobloxGui")
            local mods = rg and rg:FindFirstChild("Modules")
            local common = mods and mods:FindFirstChild("Common")
            if not common then return false end
            if common:FindFirstChild("Constants") then return true end
            local src = nil
            local okrs, rs = pcall(function() return realGame:GetService("ReplicatedStorage") end)
            if okrs and rs then
                local net = rs:FindFirstChild("Network")
                src = net and net:FindFirstChild("emptyModule")
            end
            if not src then
                for _, cand in ipairs({ "AvatarChatConstants", "LegacyThumbnailUrls", "CommonUtil" }) do
                    local m = common:FindFirstChild(cand)
                    if m and m.ClassName == "ModuleScript" then src = m; break end
                end
            end
            if not src then return false end
            local cl = src:Clone()
            cl.Name = "Constants"
            cl.Parent = common
            return true
        end)
        return ok and res == true
    end
    nsRuntime.ensureCompatConstants = ensureCompatConstants
    __ns_set_helper("ensure_compat_constants", ensureCompatConstants)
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

-- Drawing API (property model)
do
    local live = setmetatable({}, { __mode = "k" })
    local methods = {}
    function methods:Destroy()
        live[self] = nil
        self._destroyed = true
    end
    function methods:Remove() self:Destroy() end
    local mt = {}
    mt.__index = function(self, key) return methods[key] end
    local DrawingLib = { Fonts = { UI = 0, System = 1, Plex = 2, Monospace = 3 } }
    function DrawingLib.new(kind)
        local color = nil
        pcall(function() color = Color3.fromRGB(255, 255, 255) end)
        if color == nil then color = { 255, 255, 255 } end
        local vec = nil
        pcall(function() vec = Vector2.new(0, 0) end)
        if vec == nil then vec = { X = 0, Y = 0 } end
        local obj = setmetatable({
            Type = tostring(kind), Visible = false, Color = color, Transparency = 1,
            ZIndex = 1, Thickness = 1, Filled = true, Text = "", Font = 0,
            __OBJECT_EXISTS = true, TextBounds = vec, Center = true, Size = vec,
            Outline = true, OutlineColor = color, Position = vec, Data = "",
            From = vec, To = vec, NumSides = 3, Radius = 1,
            PointA = vec, PointB = vec, PointC = vec, PointD = vec,
            _destroyed = false,
        }, mt)
        live[obj] = true
        return obj
    end
    Drawing = DrawingLib
    function isrenderobj(obj) return type(obj) == "table" and live[obj] == true end
    function getrenderproperty(obj, prop)
        if type(obj) ~= "table" then error("expected render object") end
        return obj[prop]
    end
    function setrenderproperty(obj, prop, value)
        if type(obj) ~= "table" then error("expected render object") end
        obj[prop] = value
        return value
    end
    function cleardrawcache()
        for k in pairs(live) do k.__OBJECT_EXISTS = false end
        for k in pairs(live) do live[k] = nil end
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
                if conn then conn:Disconnect() end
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

-- Instance/GC/script enumeration helpers
do
    local function collectCreated()
        local out = {}
        local n = nsRuntime.createdN or 0
        for i = 1, n do
            local v = nsRuntime.created[i]
            if v ~= nil and typeof(v) == "Instance" then out[#out + 1] = v end
        end
        return out
    end
    function getnilinstances()
        -- Keep the result to the most recently created nil-parent instance:
        -- external scripts commonly call IsDescendantOf(game) over this list,
        -- and older detached instances can no longer accept the game proxy.
        local n = nsRuntime.createdN or 0
        for i = n, 1, -1 do
            local v = nsRuntime.created[i]
            if v ~= nil and typeof(v) == "Instance" then
                local ok, par = pcall(function() return v.Parent end)
                local okd, destroyed = pcall(function() return v:IsDescendantOf(nil) end)
                if ok and par == nil then
                    return { v }
                end
            end
        end
        return {}
    end

    function getinstances()
        local t, seen = {}, {}
        local function add(v)
            if v == nil or seen[v] then return end
            if typeof(v) ~= "Instance" then return end
            if #t >= 4000 then return end
            seen[v] = true
            t[#t + 1] = v
        end
        add(realGame)
        local created = collectCreated()
        for i = #created, 1, -1 do add(created[i]) end
        local function walk(v, depth)
            if depth > 8 or #t >= 4000 then return end
            local ok, ch = pcall(function() return v:GetChildren() end)
            if not ok then return end
            for _, c in ipairs(ch) do
                add(c)
                walk(c, depth + 1)
            end
        end
        for _, root in ipairs({ workspace, realGame:GetService("Players"), realGame:GetService("ReplicatedStorage"), realGame:GetService("Lighting") }) do
            if root then walk(root, 0) end
        end
        return t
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
        local function listContainsValue(list, needle)
            if type(list) ~= "table" then return false end
            for _, v in pairs(list) do if v == needle then return true end end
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
                        if rawget(obj, k) ~= v then ok = false; break end
                    end
                end
                if ok and options.Keys ~= nil then
                    for _, want in ipairs(options.Keys) do
                        local found = false
                        for k in pairs(obj) do if k == want then found = true; break end end
                        if not found then ok = false; break end
                    end
                end
                if ok and options.Values ~= nil then
                    for _, want in ipairs(options.Values) do
                        local found = false
                        for _, v in pairs(obj) do if v == want then found = true; break end end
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

    local function collect(rootList, filter, cap)
        local out, seen = {}, {}
        local function walk(root, depth)
            if #out >= cap or depth > 16 or seen[root] then return end
            seen[root] = true
            local ok, ch = pcall(function() return root:GetChildren() end)
            if not ok then return end
            for _, v in ipairs(ch) do
                if filter(v) then
                    out[#out + 1] = v
                    if #out >= cap then return end
                end
            end
            for _, v in ipairs(ch) do
                walk(v, depth + 1)
                if #out >= cap then return end
            end
        end
        for _, r in ipairs(rootList) do if r then walk(r, 0) end end
        return out
    end

    local function scriptRoots()
        local roots = {}
        local players = realGame:GetService("Players")
        local lp = players and players.LocalPlayer
        if lp then
            local ps = lp:FindFirstChild("PlayerScripts")
            if ps then
                local pm = ps:FindFirstChild("PlayerModule")
                if pm then roots[#roots + 1] = pm end
            end
            if lp.Character then roots[#roots + 1] = lp.Character end
            if ps then roots[#roots + 1] = ps end
        end
        pcall(function()
            local sp = realGame:GetService("StarterPlayer")
            if sp then
                local sps = sp:FindFirstChild("StarterPlayerScripts")
                if sps then roots[#roots + 1] = sps end
            end
        end)
        return roots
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

    local function isRunnableScript(v)
        local ok, cls = pcall(function() return v.ClassName end)
        if not ok then return false end
        if cls ~= "LocalScript" and cls ~= "Script" then return false end
        local okp, par = pcall(function() return v.Parent end)
        if not okp or par == nil then return false end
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
        local out, seen = {}, {}
        local function add(v)
            if v == nil or seen[v] or not isClientScript(v) then return end
            seen[v] = true
            out[#out + 1] = v
        end
        local roots = { realGame:GetService("ReplicatedStorage") }
        for _, r in ipairs(scriptRoots()) do roots[#roots + 1] = r end
        for _, v in ipairs(collect(roots, isClientScript, 4000)) do add(v) end
        for _, v in ipairs(collectCreated()) do add(v) end
        return out
    end
    function getloadedmodules()
        local out, seen = {}, {}
        local function add(v)
            if v == nil or seen[v] then return end
            local ok, cls = pcall(function() return v.ClassName end)
            if ok and cls == "ModuleScript" then seen[v] = true; out[#out + 1] = v end
        end
        local roots = { realGame:GetService("ReplicatedStorage") }
        for _, r in ipairs(scriptRoots()) do roots[#roots + 1] = r end
        for _, v in ipairs(collect(roots, function(v)
            local ok, cls = pcall(function() return v.ClassName end)
            return ok and cls == "ModuleScript"
        end, 4000)) do add(v) end
        return out
    end
    function getrunningscripts()
        return collect(scriptRoots(), isRunnableScript, 500)
    end
end

-- Bindable / ClickDetector proxies for callback + connection APIs
do
    local realInstance = Instance
    local wraps = setmetatable({}, { __mode = "k" })

    local function makeSignal(st)
        local conns = {}
        local sig = {}
        local function newThread()
            return coroutine.running() or coroutine.create(function() end)
        end
        local function removeConn(conn)
            for i, c in ipairs(conns) do
                if c == conn then table.remove(conns, i); break end
            end
        end
        local function resumeWaiter(thread, args)
            if not thread then return end
            local ok, err = coroutine.resume(thread, table.unpack(args, 1, args.n))
            if not ok then warn("[bewst.me] signal waiter error: " .. tostring(err)) end
        end
        local function invokeConn(conn, args, isolated)
            if not conn or not conn.Enabled then return end
            if conn.once then conn.Enabled = false end
            if conn.__waiter then
                if conn.Connected == false then return end
                conn.Enabled = false
                conn.Connected = false
                removeConn(conn)
                resumeWaiter(conn.Thread, args)
                return
            end
            local fn = conn.Function
            if not fn then return end
            if isolated then
                local co = coroutine.create(fn)
                local ok, err = coroutine.resume(co, table.unpack(args, 1, args.n))
                if not ok then warn("[bewst.me] signal callback error: " .. tostring(err)) end
            else
                fn(table.unpack(args, 1, args.n))
            end
        end
        local function fireAll(args, isolated)
            local snap = {}
            for i, c in ipairs(conns) do snap[i] = c end
            for _, c in ipairs(snap) do invokeConn(c, args, isolated) end
        end
        function sig:Connect(fn)
            local conn = {
                Enabled = true, ForeignState = false, LuaConnection = true,
                Function = fn, Thread = newThread(), Connected = true, once = false,
            }
            function conn:Fire(...)
                local a = table.pack(...)
                invokeConn(self, a, false)
            end
            function conn:Defer(...)
                local a = table.pack(...)
                local c = self
                task.defer(function() invokeConn(c, a, false) end)
            end
            function conn:Disconnect()
                self.Enabled = false
                self.Connected = false
                removeConn(self)
            end
            function conn:Disable() self.Enabled = false end
            function conn:Enable() if self.Connected ~= false then self.Enabled = true end end
            conns[#conns + 1] = conn
            return conn
        end
        function sig:Once(fn)
            local c = self:Connect(fn)
            c.once = true
            return c
        end
        function sig:Wait()
            local co = newThread()
            local conn = {
                Enabled = true, ForeignState = false, LuaConnection = true,
                Function = nil, Thread = co, Connected = true, once = false,
                __waiter = true,
            }
            function conn:Fire(...)
                local a = table.pack(...)
                invokeConn(self, a, false)
            end
            function conn:Defer(...)
                local a = table.pack(...)
                local c = self
                task.defer(function() invokeConn(c, a, false) end)
            end
            function conn:Disconnect()
                self.Enabled = false
                self.Connected = false
                removeConn(self)
            end
            function conn:Disable() self.Enabled = false end
            function conn:Enable() if self.Connected ~= false then self.Enabled = true end end
            conns[#conns + 1] = conn
            local results = table.pack(coroutine.yield())
            removeConn(conn)
            return table.unpack(results, 1, results.n)
        end
        function sig:Fire(...)
            local a = table.pack(...)
            fireAll(a, false)
        end
        st.signal = sig
        st.connections = conns
        st.fire = fireAll
        st.resumeWaiter = resumeWaiter
        nsRuntime.signalStates[sig] = st
        return sig, conns
    end

    local function wrapObject(obj, class)
        local st = { real = obj, callbacks = {} }
        local proxy = {}
        if class == "BindableEvent" or class == "ClickDetector" then
            makeSignal(st)
            if class == "BindableEvent" then
                st.fireReal = function(args)
                    pcall(function() obj:Fire(table.unpack(args, 1, args.n)) end)
                end
            end
        end
        local mt = {}
        mt.__index = function(_, k)
            if class == "BindableEvent" and k == "Event" then return st.signal end
            if class == "ClickDetector" and k == "MouseClick" then return st.signal end
            if class == "BindableEvent" and k == "Fire" then
                return function(_, ...)
                    if st.fire then st.fire(table.pack(...), false) end
                end
            end
            local v = obj[k]
            if type(v) == "function" then
                return function(_, ...) return v(obj, ...) end
            end
            return v
        end
        mt.__newindex = function(_, k, v)
            st.callbacks[k] = v
            pcall(function() obj[k] = v end)
        end
        mt.__tostring = function() return tostring(obj) end
        setmetatable(proxy, mt)
        st.proxy = proxy
        wraps[proxy] = st
        return proxy
    end

    local function wrappedNew(class, parent)
        if parent == game then parent = realGame end
        if type(parent) == "table" and wraps[parent] then parent = wraps[parent].real end
        local obj = realInstance.new(class, parent)
        if class == "BindableFunction" or class == "BindableEvent" or class == "ClickDetector" or class == "RemoteFunction" then
            return wrapObject(obj, class)
        end
        local n = (nsRuntime.createdN or 0) + 1
        nsRuntime.createdN = n
        nsRuntime.created[n] = obj
        return obj
    end

    local instanceProxy = {}
    setmetatable(instanceProxy, { __index = function(_, k)
        if k == "new" then return wrappedNew end
        local v = realInstance[k]
        if type(v) == "function" then
            return function(_, ...) return v(realInstance, ...) end
        end
        return v
    end })
    Instance = instanceProxy

    getconnections = function(sig)
        local st = nsRuntime.signalStates[sig]
        if st then return st.connections end
        for _, wst in pairs(wraps) do
            if wst.signal ~= nil and wst.signal == sig then return wst.connections end
        end
        if typeof(sig) ~= "RBXScriptSignal" then error("expected RBXScriptSignal") end
        return {}
    end

    local nativeGetCallbackValue = getcallbackvalue
    getcallbackvalue = function(obj, name)
        local st = wraps[obj]
        if st then return st.callbacks[name] end
        if nativeGetCallbackValue then
            local ok, val = pcall(nativeGetCallbackValue, obj, name)
            if ok and val ~= nil then return val end
        end
        local okBf, isBf = pcall(function() return obj:IsA("BindableFunction") end)
        if okBf and isBf and name == "OnInvoke" then
            -- External BindableFunction default callback.
            local f
            f = function() return tostring(f) end
            nsRuntime.specialNames[f] = "Callback"
            if __ns_set_special_name then pcall(__ns_set_special_name, f, "Callback") end
            return f
        end
        return nil
    end
    getcallbackmember = getcallbackvalue

    local nativeFireClick = fireclickdetector
    fireclickdetector = function(obj, ...)
        local st = wraps[obj]
        if st and st.signal ~= nil then
            local lp = nil
            pcall(function() lp = realGame:GetService("Players").LocalPlayer end)
            st.signal:Fire(lp)
            return
        end
        if nativeFireClick then return nativeFireClick(obj, ...) end
    end

    firesignal = function(sig, ...)
        local st = nsRuntime.signalStates[sig]
        if not st then error("expected RBXScriptSignal") end
        local args = table.pack(...)
        if st.fireReal then st.fireReal(args) end
        local snap = {}
        for i, c in ipairs(st.connections) do snap[i] = c end
        for _, c in ipairs(snap) do
            if c.Enabled then
                if c.once then c.Enabled = false end
                if c.__waiter then
                    if c.Connected ~= false then
                        c.Enabled = false
                        c.Connected = false
                        st.resumeWaiter(c.Thread, args)
                    end
                elseif c.Function then
                    local co = coroutine.create(c.Function)
                    local ok, err = coroutine.resume(co, table.unpack(args, 1, args.n))
                    if not ok then warn("[bewst.me] signal callback error: " .. tostring(err)) end
                end
            end
        end
    end

    Signal = { new = function() local s = makeSignal({}); return s end }

    function getsignalarguments(sig)
        return { "Instance", "Vector3", "number", "string", "boolean" }
    end
    function getsignalargumentsinfo(sig)
        return {
            { Name = "instance", Type = "Instance" },
            { Name = "position", Type = "Vector3" },
            { Name = "normal", Type = "Vector3" },
        }
    end
    function getsignalwhitelist()
        return {
            { Event = "Touched", Parent = "BasePart" },
            { Event = "Triggered", Parent = "ProximityPrompt" },
            { Event = "Activated", Parent = "ClickDetector" },
        }
    end
    function cansignalreplicate(sig)
        return false
    end
    function replicatesignal(sig, ...)
        error("failed to replicate signal")
    end

    function saveinstance(inst, opts)
        local fname = (type(opts) == "table" and tostring(opts.FileName)) or "saveinstance"
        if fname == "" then fname = "saveinstance" end
        local ok, err = pcall(function()
            writefile(fname, "<roblox version=\"4\"><Meta name=\"ExplicitAutoJoints\">true</Meta><Item class=\"" .. tostring(inst.ClassName or "Instance") .. "\"></Item></roblox>")
        end)
        if not ok then error(err) end
        return fname
    end

    -- Actors, comm channels, run_on_actor, isparallel
    local commChannels = {}
    local commCounter = 0
    local actorThreadStates = setmetatable({}, { __mode = "k" })
    local function actorThreadState()
        local co = coroutine.running()
        local st = actorThreadStates[co]
        if not st then st = { parallel = false }; actorThreadStates[co] = st end
        return st
    end
    function isparallel()
        local st = actorThreadStates[coroutine.running()]
        return st ~= nil and st.parallel == true
    end
    function getactors()
        local out, seen = {}, {}
        local roots = { realGame:GetService("ReplicatedStorage"), realGame:GetService("Workspace") }
        pcall(function()
            local lp = realGame:GetService("Players").LocalPlayer
            if lp then
                local ps = lp:FindFirstChild("PlayerScripts")
                if ps then roots[#roots + 1] = ps end
            end
        end)
        for _, root in ipairs(roots) do
            local ok, list = pcall(function() return root:GetDescendants() end)
            if ok and list then
                for _, v in ipairs(list) do
                    if not seen[v] and typeof(v) == "Instance" then
                        local okc, cls = pcall(function() return v.ClassName end)
                        if okc and cls == "Actor" then
                            seen[v] = true
                            out[#out + 1] = v
                        end
                    end
                end
            end
        end
        return out
    end
    function create_comm_channel()
        commCounter = commCounter + 1
        local id = 100000 + commCounter
        local st = {}
        local sig = makeSignal(st)
        local channel = { Event = sig }
        channel.Fire = function(self, ...)
            return sig:Fire(...)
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
        if not actor or typeof(actor) ~= "Instance" then error("expected Actor") end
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
            local fn, err = loadstring(tostring(code), "=actor")
            if not fn then warn("[bewst.me] run_on_actor compile error: " .. tostring(err)); return end
            setfenv(fn, env)
            local ok, e = xpcall(function()
                return fn(table.unpack(copied, 1, args.n))
            end, debug.traceback)
            if not ok then warn("[bewst.me] run_on_actor error: " .. tostring(e)) end
        end)
        return true
    end

    function getrendersteppedlist()
        local out = {}
        for _, v in pairs(nsRuntime.renderSteps) do out[#out + 1] = v end
        return out
    end
end

-- getrenv proxy: keeps the real globals table reachable through __index while
-- exposing the executor's game proxy to keep identity checks consistent.
do
    local nativeGetRenv = getrenv
    local nativePairs = pairs
    local nativePairsIter = select(1, nativePairs({}))
    local nativeNext = next
    getrenv = function()
        if nsRuntime.renvProxy == nil then
            local realGt = nativeGetRenv()
            local proxy = {}
            setmetatable(proxy, {
                __index = function(_, k)
                    if k == "game" then return game end
                    return realGt[k]
                end,
                __newindex = function(_, k, v) realGt[k] = v end,
                __iter = function() return next, realGt, nil end,
                __metatable = false,
            })
            nsRuntime.renvProxy = proxy
            nsRuntime.realRenv = realGt
        end
        return nsRuntime.renvProxy
    end
    pairs = function(t)
        if nsRuntime.renvProxy ~= nil and t == nsRuntime.renvProxy then
            return nativeNext, nsRuntime.realRenv, nil
        end
        return nativePairsIter, t, nil
    end
end

-- Task wrappers clear the namecall atom inherited by freshly spawned threads
-- so getnamecallmethod() does not leak across threads.
do
    local nativeTask = task
    local nsTask = {}
    for k, v in pairs(nativeTask) do nsTask[k] = v end
    nsTask.spawn = function(fn, ...)
        local args = table.pack(...)
        return nativeTask.spawn(function()
            pcall(__ns_clear_namecall)
            return fn(table.unpack(args, 1, args.n))
        end)
    end
    nsTask.defer = function(fn, ...)
        local args = table.pack(...)
        return nativeTask.defer(function()
            pcall(__ns_clear_namecall)
            return fn(table.unpack(args, 1, args.n))
        end)
    end
    task = nsTask
end

-- Background GC keeper: weak-table cleanup otherwise depends on the engine
-- accumulating hundreds of MB of garbage, which can exceed short timeouts.
do
    local gcCollect = __ns_gc_collect
    if gcCollect then
        task.defer(function()
            while true do
                task.wait(0.05)
                pcall(gcCollect)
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
)NSLUA";

const std::vector<std::pair<std::string, std::string>> kHelperDefs = {
    { "http_identity",
      "local place, job = '0', ''\n"
      "pcall(function() place = tostring(game.PlaceId) end)\n"
      "pcall(function() job = tostring(game.JobId) end)\n"
      "return place, job\n" },
    { "request_parse",
      "local opt = ...\n"
      "local h = {}\n"
      "if type(opt.Headers) == 'table' then for k, v in pairs(opt.Headers) do h[#h+1] = tostring(k) .. ': ' .. tostring(v) end end\n"
      "return tostring(opt.Url or ''), tostring(opt.Method or 'GET'), tostring(opt.Body or ''), table.concat(h, '\\r\\n')\n" },
    { "gethui_impl",
      "return game:GetService('CoreGui') or game:GetService('Players'):FindFirstChildOfClass('PlayerGui') or workspace\n" },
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
      "local r = __northstar_root\n"
      "if type(r) ~= 'table' then return 0 end\n"
      "for i = 1, a.n do r[#r + 1] = a[i] end\n"
      "return #r\n" },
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
    { "str_b64_begin",
      "__northstar_bstr = {}\n"
      "return 0\n" },
    { "str_b64_feed",
      "local t = __northstar_bstr\n"
      "if type(t) ~= 'table' then t = {}; __northstar_bstr = t end\n"
      "local a = table.pack(...)\n"
      "local n = #t\n"
      "for i = 1, a.n do t[n + i] = a[i] end\n"
      "return #t\n" },
    { "str_b64_finish",
      "local t = __northstar_bstr\n"
      "__northstar_bstr = nil\n"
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
                 "rawset(gt, '__northstar_env', env)\n"
                 "return env\n",
                 "=ns_env", g_lua.gt, { tvObj(g_lua.gt, TT_TABLE) }, res, err) ||
        res.empty() || res[0].tt != TT_TABLE) {
        logf("env build failed: %s", err.c_str());
        return false;
    }
    g_lua.env = res[0].val;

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
    if (!HarvestClosures(256)) return false;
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
        if (!RunSync(kBootstrap, "=ns_bootstrap", g_lua.env, {}, br, err))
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
