local which = "sunc"
local src = readfile(which == "sunc" and "sunc_check.luau" or "unc_check.luau")
local env = setmetatable({}, { __index = getgenv() })
local fn, err = loadstring(src, "=check")
if not fn then writefile("faithful_err.txt", tostring(err)) return end
setfenv(fn, env)
local ok, e = xpcall(fn, debug.traceback)
writefile("faithful_err.txt", tostring(ok) .. " " .. tostring(e))

