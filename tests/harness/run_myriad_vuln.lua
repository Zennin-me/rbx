task.spawn(function()
  local f = getgenv().__RUN_MYRIAD_VULN
  writefile("run_myriad_vuln_stage.txt", "runner=" .. type(f))
  if type(f) == "function" then
    local ok, err = pcall(f)
    writefile("run_myriad_vuln_stage.txt", "called=" .. tostring(ok) .. ":" .. tostring(err))
  end
end)
