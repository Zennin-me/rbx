local which = select(1, getgenv().__CHECK_NAME)
local src = readfile(which == "sunc" and "sunc_check.luau" or "unc_check.luau")
local outFile = which == "sunc" and "sunc_out.txt" or "unc_out.txt"
local buf = {}
local function fmt(...)
  local parts = {}
  for i = 1, select('#', ...) do parts[i] = tostring(select(i, ...)) end
  return table.concat(parts, "\t")
end
local env = setmetatable({
  print = function(...) buf[#buf+1] = fmt(...) end,
  warn = function(...) buf[#buf+1] = "WARN " .. fmt(...) end,
}, { __index = getgenv() })
local fn, err = loadstring(src, "=check")
if not fn then writefile(outFile, "LOADERR " .. tostring(err)) return end
setfenv(fn, env)
local ok, e = xpcall(fn, debug.traceback)
buf[#buf+1] = "HARNESS_OK " .. tostring(ok) .. " " .. tostring(e)
task.wait(10)
writefile(outFile, table.concat(buf, "\n"))
