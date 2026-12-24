param(
    [switch]$SkipBuild,
    [switch]$Launch,
    [switch]$NoDesktopShortcut,
    [switch]$Dev,
    [string]$InstallDir = "",
    [string]$DistDir = ""
)
$ErrorActionPreference = "Stop"
$repo = $PSScriptRoot

# -Dev installs the dev loader: BEWST_DEV rbx-exec.exe (no gate, no locker
# page) plus the same DLL/GUI assets, into its own folder so it never
# overwrites the release install.
if (-not $InstallDir) {
    $InstallDir = Join-Path $env:LOCALAPPDATA $(if ($Dev) { "bewst.me-dev" } else { "bewst.me" })
}
if (-not $DistDir) {
    $DistDir = Join-Path $repo $(if ($Dev) { "dist\bewst.me-dev" } else { "dist\bewst.me" })
}

if (-not $SkipBuild) {
    $buildArgs = @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", (Join-Path $repo "executor\build.ps1"))
    if ($Dev) { $buildArgs += "-Dev" }
    & powershell @buildArgs
    if ($LASTEXITCODE -ne 0) { throw "executor build failed" }
}

function Initialize-BewstLayout([string]$root) {
    foreach ($d in @("bin", "logs", "workspace", "scripts", "autoexec", "profiles", "dumps", "assets")) {
        New-Item -ItemType Directory -Force -Path (Join-Path $root $d) | Out-Null
    }
}
Initialize-BewstLayout $InstallDir
Initialize-BewstLayout $DistDir

$binSrc = Join-Path $repo $(if ($Dev) { "executor\bin\dev" } else { "executor\bin" })
$binaries = @("bewst.me.exe", "rbx-exec.exe", "executor.dll", "violation-reader.exe", "WebView2Loader.dll")
foreach ($destRoot in @($InstallDir, $DistDir)) {
    foreach ($b in $binaries) {
        $src = Join-Path $binSrc $b
        if (Test-Path $src) { Copy-Item $src (Join-Path (Join-Path $destRoot "bin") $b) -Force }
    }
    $webSrc = Join-Path $binSrc "web"
    if (Test-Path $webSrc) {
        $webDest = Join-Path (Join-Path $destRoot "bin") "web"
        Remove-Item $webDest -Recurse -Force -ErrorAction SilentlyContinue
        Copy-Item $webSrc $webDest -Recurse -Force
    }
    $inc = Join-Path $repo "executor\include"
    if (Test-Path (Join-Path $inc "executor_profile.hpp")) {
        Copy-Item (Join-Path $inc "executor_profile.hpp") (Join-Path $destRoot "profiles\executor_profile.hpp") -Force
    }
    if (Test-Path (Join-Path $inc "profile_version.txt")) {
        Copy-Item (Join-Path $inc "profile_version.txt") (Join-Path $destRoot "profiles\active_version.txt") -Force
    }
    $sample = @'
-- bewst.me example script
local players = game:GetService("Players")
local me = players.LocalPlayer
local part = Instance.new("Part")
part.Name = "bewst_example"
print("Hello from bewst.me!", part.ClassName, me and me.Name)
part:Destroy()
'@
    $welcome = @'
-- Welcome to bewst.me
-- Press F5 (or Execute) to run this script in Roblox.
local players = game:GetService("Players")
local me = players.LocalPlayer
print("Hello from bewst.me!", me and me.Name or "(not in game yet)")

-- Files saved in Workspace are available to readfile/writefile.
-- Scripts saved in AutoExec run automatically when the executor attaches.
'@
    Set-Content -Path (Join-Path $destRoot "scripts\example.lua") -Value $sample -Encoding ASCII
    $welcomePath = Join-Path $destRoot "workspace\welcome.lua"
    if (-not (Test-Path $welcomePath)) {
        Set-Content -Path $welcomePath -Value $welcome -Encoding ASCII
    }
    $autoReadme = Join-Path $destRoot "autoexec\README.md"
    Set-Content -Path $autoReadme -Value "Place ``.lua`` or ``.luau`` scripts here. They run automatically each time the executor attaches or re-initializes." -Encoding ASCII
    $oldAutoReadme = Join-Path $destRoot "autoexec\README.txt"
    if (Test-Path $oldAutoReadme) { Remove-Item $oldAutoReadme -Force }
    $gateNote = if ($Dev) { "dev loader: licence gate compiled out (BEWST_DEV), no unlock page" } else { "release loader: licence gate (locker unlock, or bewst-premium.auth beside rbx-exec.exe)" }
    $readme = @"
bewst.me layout  [$gateNote]
  bin\        bewst.me.exe (WebView2 liquid-glass UI), rbx-exec.exe, executor.dll,
              violation-reader.exe, WebView2Loader.dll, web\ (UI assets)
  profiles\   generated executor_profile.hpp + active version
  scripts\    user scripts (example.lua)
  autoexec\   scripts that run automatically on attach (see README.md)
  workspace\  sandboxed readfile/writefile/listfiles root (welcome.lua)
  logs\       executor.log
  dumps\      optional dumper output
  assets\     custom background images / animated GIFs (also editable in Settings)
"@
    Set-Content -Path (Join-Path $destRoot "README.txt") -Value $readme -Encoding ASCII
    $launcher = "@echo off`r`nstart `"`" `"%~dp0bin\bewst.me.exe`" %*`r`n"
    Set-Content -Path (Join-Path $destRoot "bewst.bat") -Value $launcher -Encoding ASCII
}

if (-not $NoDesktopShortcut) {
    try {
        $desktop = [Environment]::GetFolderPath("Desktop")
        if ($desktop) {
            $linkName = if ($Dev) { "bewst.me (dev).lnk" } else { "bewst.me.lnk" }
            $ws = New-Object -ComObject WScript.Shell
            $lnk = $ws.CreateShortcut((Join-Path $desktop $linkName))
            $lnk.TargetPath = Join-Path $InstallDir "bin\bewst.me.exe"
            $lnk.WorkingDirectory = Join-Path $InstallDir "bin"
            $lnk.IconLocation = Join-Path $InstallDir "bin\bewst.me.exe,0"
            $lnk.Save()
        }
    } catch { Write-Warning "could not create desktop shortcut: $_" }
}

Write-Host "[+] install layout: $InstallDir"
Write-Host "[+] dist layout   : $DistDir"
if ($Launch) {
    Start-Process -FilePath (Join-Path $InstallDir "bin\bewst.me.exe")
}
