task.spawn(function()
  writefile("load_test_stage.txt", "start")
  local ok, body = pcall(readfile, "myriad_test.luau")
  writefile("load_test_stage.txt", "read:" .. tostring(ok) .. ":" .. tostring(type(body) == "string" and #body or body))
  if type(body) ~= "string" then return end
  local okc, fn = pcall(loadstring, body, "=myriad")
  writefile("load_test_stage.txt", "compile:" .. tostring(okc) .. ":" .. tostring(type(fn) == "function" and "" or fn))
  if type(fn) ~= "function" then return end
  local okr, err = pcall(fn)
  writefile("load_test_stage.txt", "run:" .. tostring(okr) .. ":" .. tostring(err) .. ":runner=" .. type(getgenv().__RUN_MYRIAD_STANDARDS))
end)
