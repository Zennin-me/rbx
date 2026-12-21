task.spawn(function()
  local ok, err = pcall(function()
    local ch = game:GetService("Players").LocalPlayer.Character
    local hrp = ch:FindFirstChild("HumanoidRootPart")
    local cam = workspace.CurrentCamera
    local x0 = cam.CFrame.Position.X
    local p0 = hrp.Position.X
    local subj = tostring(cam.CameraType)
    hrp.CFrame = hrp.CFrame + Vector3.new(25, 0, 0)
    task.wait(0.5)
    local msg = "subj=" .. subj .. " camX=" .. x0 .. "->" .. cam.CFrame.Position.X .. " hrpX=" .. p0 .. "->" .. hrp.Position.X
    writefile("camtele2.txt", msg)
    hrp.CFrame = hrp.CFrame + Vector3.new(-25, 0, 0)
  end)
  if not ok then writefile("camtele2_err.txt", tostring(err)) end
end)
