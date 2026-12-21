task.spawn(function()
  local f = getgenv().__RUN_MYRIAD_STANDARDS
  writefile("run_myriad_stage.txt", "runner=" .. type(f))
  if type(f) == "function" then
    local ok, err = pcall(f)
    writefile("run_myriad_stage.txt", "called=" .. tostring(ok) .. ":" .. tostring(err))
  end
end)
