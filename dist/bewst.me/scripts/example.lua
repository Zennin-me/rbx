-- bewst.me example script
local players = game:GetService("Players")
local me = players.LocalPlayer
local part = Instance.new("Part")
part.Name = "bewst_example"
print("Hello from bewst.me!", part.ClassName, me and me.Name)
part:Destroy()
